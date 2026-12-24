package wire

import (
	"bufio"
	"crypto/rand"
	"crypto/sha1"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"time"
)

// RFC6455 最小**客户端**（与服务端 ws.go 对称，D4：不引入 gorilla/websocket）。
//
// 为什么客户端角色也进生产包（而不是只放在测试夹具里）：
//   - `signtool` 与冒烟脚本要能用**真实二进制**验证 ws 承载（QA F4/F11）。
//     用进程内假 Conn 验证「--transport ws 接线对不对」是自欺——那恰好把
//     「flag 有没有接进 app.Run / 真实 socket 上的握手是否可行」这些真问题绕过去了；
//   - 客户端是桌面控制端未来的调试入口（`signtool probe`），放测试包里迟早要搬出来。
//
// 边界（写清楚免得被当成"已完成"）：只做握手 + 掩码写 + 非掩码读 + ping/pong/close +
// 分片拼接。不做扩展协商（permessage-deflate）、子协议、代理、TLS。
// 读方向不和服务端共用 readFrame：掩码校验方向相反（客户端不得收到掩码帧），
// 共用一份只会引入一个「角色开关」，比两份 20 行代码更难读。

// 帧 opcode 在 ws.go 里已定义（同一套常量两角色通用）。

// WSClientOptions 客户端握手参数。
type WSClientOptions struct {
	// Host 写进 Host 头；空则用 "localhost"。
	Host string
	// Path 请求路径；空则用 "/signaling"。
	Path string
	// Key 指定 Sec-WebSocket-Key；空则每连接随机生成 16 字节。
	// 只有测试/诊断需要固定它（否则无法在服务端配置前算出期望的 Accept）。
	Key string
	// MaxMessageBytes 单条消息上限；<=0 用 DefaultMaxMessageBytes。
	MaxMessageBytes int
}

// FrameWriter 暴露「原样写一个帧」的能力（诊断 / 协议级测试用）。
//
// 为什么要导出：违规控制帧（200 字节 ping、FIN=0 的 ping）用 WriteMessage 表达不出来，
// 而它们正是 QA F2 的复现路径；夹具与 signtool 都需要造这种帧。
// 正常业务代码只用 Conn 接口，不会碰到它。
type FrameWriter interface {
	WriteFrame(opcode byte, payload []byte) error
}

// wsClientConn 实现 Conn（客户端角色）。
type wsClientConn struct {
	rwc    io.ReadWriteCloser
	reader *bufio.Reader
	max    int

	// mask 本连接的掩码 key（RFC6455 §5.3 要求不可预测，因此每连接随机生成）。
	mask [4]byte

	writer frameWriter
	state  closer

	// 关闭序列只跑一次（与服务端 Close 同一套语义，见 ws.go 的说明）。
	closeOnce sync.Once

	closeErr error
}

// NewWebSocketClient 在已有连接上完成客户端握手，返回可收发消息的 Conn。
//
// 握手校验严格按 RFC：状态行必须是 101，且 Sec-WebSocket-Accept 必须等于
// base64(sha1(key + GUID))——只比对 101 会放过「服务端 accept 算错」的缺陷
// （那种服务端在浏览器里必然失败，却能被宽松的测试客户端放过去）。
// 握手失败时连接已关闭，错误里 Jo进 关闭错误。
func NewWebSocketClient(rwc io.ReadWriteCloser, cfg WSClientOptions) (Conn, error) {
	max := cfg.MaxMessageBytes
	if max <= 0 {
		max = DefaultMaxMessageBytes
	}
	host := cfg.Host
	if host == "" {
		host = "localhost"
	}
	path := cfg.Path
	if path == "" {
		path = "/signaling"
	}
	key := cfg.Key
	if key == "" {
		generated, err := clientKey()
		if err != nil {
			return nil, errors.Join(err, rwc.Close())
		}
		key = generated
	}
	request := "GET " + path + " HTTP/1.1\r\n" +
		"Host: " + host + "\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Key: " + key + "\r\n" +
		"Sec-WebSocket-Version: 13\r\n\r\n"
	if _, err := rwc.Write([]byte(request)); err != nil {
		return nil, errors.Join(fmt.Errorf("%w: 写握手请求: %v", ErrHandshake, err), rwc.Close())
	}

	reader := bufio.NewReaderSize(rwc, 4096)
	if err := readHandshakeResponse(reader, key); err != nil {
		return nil, errors.Join(err, rwc.Close())
	}
	conn := &wsClientConn{rwc: rwc, reader: reader, max: max}
	if err := conn.initMask(); err != nil {
		return nil, errors.Join(err, rwc.Close())
	}
	return conn, nil
}

// clientKey 生成 16 字节随机 key 的 base64（RFC6455 §4.1）。
func clientKey() (string, error) {
	var raw [16]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", fmt.Errorf("%w: 生成 Sec-WebSocket-Key: %v", ErrHandshake, err)
	}
	return base64.StdEncoding.EncodeToString(raw[:]), nil
}

// readHandshakeResponse 读响应行 + 头部，校验 101 与 Sec-WebSocket-Accept。
func readHandshakeResponse(reader *bufio.Reader, key string) error {
	total := 0
	readLine := func() (string, error) {
		if total >= maxHandshakeBytes {
			return "", fmt.Errorf("%w: 响应头超过 %d 字节", ErrHandshake, maxHandshakeBytes)
		}
		line, err := readLineLimited(reader, maxHandshakeBytes-total)
		if err != nil {
			if errors.Is(err, ErrHandshake) {
				return "", fmt.Errorf("%w: 响应头超过 %d 字节", ErrHandshake, maxHandshakeBytes)
			}
			return "", fmt.Errorf("%w: 读响应头: %v", ErrHandshake, err)
		}
		total += len(line)
		return line, nil
	}
	status, err := readLine()
	if err != nil {
		return err
	}
	// 只认 101 Switching Protocols：200/400 都是「对面根本不是 ws 服务端」。
	if !strings.HasPrefix(status, "HTTP/1.1 101") {
		return fmt.Errorf("%w: 期望 101 Switching Protocols，实际 %q", ErrHandshake, strings.TrimRight(status, "\r\n"))
	}
	sum := sha1.Sum([]byte(key + wsGUID))
	want := base64.StdEncoding.EncodeToString(sum[:])
	upgraded := false
	for {
		line, err := readLine()
		if err != nil {
			return err
		}
		trimmed := strings.TrimRight(line, "\r\n")
		if trimmed == "" {
			break
		}
		name, value, found := strings.Cut(trimmed, ":")
		if !found {
			continue
		}
		switch strings.ToLower(strings.TrimSpace(name)) {
		case "sec-websocket-accept":
			if strings.TrimSpace(value) != want {
				return fmt.Errorf("%w: Sec-WebSocket-Accept 不匹配", ErrHandshake)
			}
			upgraded = true
		case "upgrade":
			if !strings.EqualFold(strings.TrimSpace(value), "websocket") {
				return fmt.Errorf("%w: Upgrade 头为 %q", ErrHandshake, value)
			}
		}
	}
	if !upgraded {
		return fmt.Errorf("%w: 响应里没有 Sec-WebSocket-Accept", ErrHandshake)
	}
	return nil
}

// initMask 取本连接的掩码 key。
func (c *wsClientConn) initMask() error {
	if _, err := rand.Read(c.mask[:]); err != nil {
		return fmt.Errorf("wire: ws 生成掩码 key: %w", err)
	}
	return nil
}

// WriteMessage 以掩码二进制帧发送（客户端→服务端必须掩码，RFC6455 §5.1）。
func (c *wsClientConn) WriteMessage(payload []byte) error {
	if len(payload) > c.max {
		return ErrTooLarge
	}
	return c.writeFrame(opBinary, payload)
}

// WriteFrame 原样写一个帧（见 FrameWriter 的说明：诊断/测试用）。
func (c *wsClientConn) WriteFrame(opcode byte, payload []byte) error {
	return c.writeFrame(opcode, payload)
}

func (c *wsClientConn) writeFrame(opcode byte, payload []byte) error {
	// 闸门与写帧同一把锁（同 ws.go 的说明：分开做会留下 close 之后还能写 data 的窗口）。
	return c.writer.write(c.rwc, c.state.beginWrite, opcode, payload, &c.mask)
}

// ReadMessage 拼出一条完整消息，按 RFC 处理 ping/pong/close 与分片。
//
// 收到 close 时只返回 io.EOF，不在这里回 close 帧：调用方看到 EOF 后会走 Close()，
// 而 Close() 的关闭序列本来就会发一次 close(1000)（不重复发帧，也不与并发写争锁）。
func (c *wsClientConn) ReadMessage() ([]byte, error) {
	var message []byte
	started := false
	for {
		fin, opcode, payload, err := c.readFrame()
		if err != nil {
			return nil, err
		}
		switch {
		case opcode == opClose:
			// 载荷合法性同样要校验：0 字节或 2 字节状态码，1 字节是非法长度。
			if err := validateClosePayload(payload); err != nil {
				return nil, err
			}
			return nil, io.EOF
		case opcode == opPing:
			if err := c.writeFrame(opPong, payload); err != nil {
				return nil, err
			}
		case opcode == opPong:
			// 心跳应答，对消息层透明。
		case opcode == opText || opcode == opBinary:
			if started {
				return nil, fmt.Errorf("%w: 上一条消息未结束就开了新消息", ErrBadFrame)
			}
			message = append(message, payload...)
			started = true
		case opcode == opContinuation:
			if !started {
				return nil, fmt.Errorf("%w: continuation 前没有起始帧", ErrBadFrame)
			}
			message = append(message, payload...)
		default:
			return nil, fmt.Errorf("%w: 未知 opcode 0x%X", ErrBadFrame, opcode)
		}
		// 单帧长度在 readFrame 里已按 c.max 卡过，但分片累计后仍可能超限：
		// 不在这里再判一次，恶意服务端就能用多片小帧把客户端内存撑到无界。
		if len(message) > c.max {
			return nil, ErrTooLarge
		}
		if fin && started {
			return message, nil
		}
	}
}

// readFrame 读一帧。客户端角色：RSV 必须为 0，服务端帧不得掩码。
func (c *wsClientConn) readFrame() (bool, byte, []byte, error) {
	var header [2]byte
	if _, err := io.ReadFull(c.reader, header[:]); err != nil {
		return false, 0, nil, err
	}
	if header[0]&0x70 != 0 {
		return false, 0, nil, fmt.Errorf("%w: RSV 位非 0（未协商扩展）", ErrBadFrame)
	}
	fin := header[0]&0x80 != 0
	opcode := header[0] & 0x0F
	length, err := DecodeFrameLength(c.reader, header[1]&0x7F)
	if err != nil {
		return false, 0, nil, err
	}
	// 控制帧的 FIN / 125 字节上限：两个方向同样适用（RFC6455 §5.5）。
	// 位置与 readFrame 相同——长度解析之后、读载荷之前，不先分配缓冲。
	if opcode&opControlMask != 0 && (!fin || length > maxControlPayload) {
		return false, 0, nil, fmt.Errorf("%w: 服务端控制帧违规（FIN=%v, 载荷 %d 字节）", ErrBadFrame, fin, length)
	}
	if header[1]&0x80 != 0 {
		return false, 0, nil, fmt.Errorf("%w: 服务端帧不得掩码", ErrBadFrame)
	}
	if length > uint64(c.max) {
		return false, 0, nil, ErrTooLarge
	}
	payload := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(c.reader, payload); err != nil {
			return false, 0, nil, err
		}
	}
	return fin, opcode, payload, nil
}

// Close 发 close(1000) 后关底层连接；关闭序列只跑一次，错误不吞。
func (c *wsClientConn) Close() error {
	c.closeOnce.Do(func() {
		c.state.markClosed()
		sendErr := c.writer.write(c.rwc, nil, opClose, closePayload(closeNormal), &c.mask)
		if sendErr != nil {
			sendErr = fmt.Errorf("wire: ws client send close frame: %w", sendErr)
		}
		c.closeErr = errors.Join(sendErr, c.rwc.Close())
	})
	return c.closeErr
}

// DialWebSocket 连到 addr 并完成客户端握手（signtool / 冒烟脚本用）。
//
// 超时只覆盖建连与握手：握手是同步的，卡住说明对面不是 ws 服务端，
// 早点失败比在业务层看到「第一条消息永远收不到」好排查。
func DialWebSocket(addr string, timeout time.Duration) (Conn, error) {
	conn, err := net.DialTimeout("tcp", addr, timeout)
	if err != nil {
		return nil, fmt.Errorf("wire: 连接 %s 失败: %w", addr, err)
	}
	if timeout > 0 {
		if err := conn.SetDeadline(time.Now().Add(timeout)); err != nil {
			return nil, errors.Join(fmt.Errorf("wire: 设置握手超时: %w", err), conn.Close())
		}
	}
	client, err := NewWebSocketClient(conn, WSClientOptions{Host: addr})
	if err != nil {
		return nil, err
	}
	// 握手完成，撤掉超时（业务阶段由调用方自己的超时控制）。
	if timeout > 0 {
		if err := conn.SetDeadline(time.Time{}); err != nil {
			return nil, errors.Join(fmt.Errorf("wire: 清除握手超时: %w", err), client.Close())
		}
	}
	return client, nil
}
