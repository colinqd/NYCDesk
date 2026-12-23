package wire

import (
	"bufio"
	"bytes"
	"io"
	"net"
	"sync"
	"time"
)

// ndjsonConn：一行一条 JSON（Newline Delimited JSON）。
//
// 边界处理刻意写全，因为这是「本机联调」唯一的可见通道：
//   - 忽略空行（脚本里 echo 换行很常见）；
//   - 允许最后一行没有换行符（进程被 kill 时的残包）；
//   - 超过 maxBytes 立刻拒绝，不继续把内存吃满；
//   - 读到 EOF 且已有半行数据时，把半行当完整消息（然后再返回 EOF）。
type ndjsonConn struct {
	rwc    io.ReadWriteCloser
	reader *bufio.Reader
	max    int

	writeMu sync.Mutex
	state   closer
}

// NewNDJSON 用默认上限构造。
func NewNDJSON(rwc io.ReadWriteCloser) Conn {
	return NewNDJSONWithLimit(rwc, DefaultMaxMessageBytes)
}

// NewNDJSONWithLimit 指定单条消息上限（测试与脚本注入用）。
func NewNDJSONWithLimit(rwc io.ReadWriteCloser, maxBytes int) Conn {
	if maxBytes <= 0 {
		maxBytes = DefaultMaxMessageBytes
	}
	return &ndjsonConn{rwc: rwc, reader: bufio.NewReaderSize(rwc, 4096), max: maxBytes}
}

// RemoteAddr 转交承载层的真实远端地址，供上层（限流）当键使用。
// 内存 Conn（单测、net.Pipe 之外的自造 rwc）没有这个概念时返回 nil。
func (c *ndjsonConn) RemoteAddr() net.Addr {
	if ra, ok := c.rwc.(remoteAddrer); ok {
		return ra.RemoteAddr()
	}
	return nil
}

// SetReadDeadline / SetWriteDeadline 转发到底层连接（若支持）。上层用它做空闲/写超时。
func (c *ndjsonConn) SetReadDeadline(at time.Time) error { return forwardReadDeadline(c.rwc, at) }

func (c *ndjsonConn) SetWriteDeadline(at time.Time) error { return forwardWriteDeadline(c.rwc, at) }

func (c *ndjsonConn) ReadMessage() ([]byte, error) {
	for {
		line, err := c.readLine()
		if err != nil {
			return nil, err
		}
		trimmed := bytes.TrimRight(line, "\r\n")
		trimmed = bytes.TrimSpace(trimmed)
		if len(trimmed) == 0 {
			continue // 空行：继续读下一条，不当错误
		}
		out := make([]byte, len(trimmed))
		copy(out, trimmed)
		return out, nil
	}
}

func (c *ndjsonConn) readLine() ([]byte, error) {
	var buffer []byte
	for {
		chunk, err := c.reader.ReadSlice('\n')
		buffer = append(buffer, chunk...)
		if len(buffer) > c.max {
			return nil, ErrTooLarge
		}
		switch {
		case err == nil:
			return buffer, nil
		case err == bufio.ErrBufferFull:
			continue
		case err == io.EOF && len(buffer) > 0:
			return buffer, nil
		case err == io.EOF:
			return nil, io.EOF
		default:
			return nil, err
		}
	}
}

func (c *ndjsonConn) WriteMessage(payload []byte) error {
	if err := c.state.beginWrite(); err != nil {
		return err
	}
	if len(payload) > c.max {
		return ErrTooLarge
	}
	frame := make([]byte, 0, len(payload)+1)
	frame = append(frame, payload...)
	frame = append(frame, '\n')

	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	return writeFully(c.rwc, frame, "ndjson")
}

func (c *ndjsonConn) Close() error {
	if !c.state.markClosed() {
		return nil
	}
	return c.rwc.Close()
}
