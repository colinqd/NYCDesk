package wire

import (
	"bufio"
	"crypto/sha1"
	"encoding/base64"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"time"
)

// 自实现 RFC6455 最小 WebSocket 服务端（D4：不引入 gorilla/websocket）。
//
// 只实现 P0 需要的部分：
//   * 握手：Upgrade/Connection/Sec-WebSocket-Version=13/Sec-WebSocket-Key；
//   * 帧：单帧、分片（continuation）、掩码（客户端→服务端必须掩码）、ping/pong、close；
//   * 拒绝：RSV 位非 0、未掩码的客户端帧、超过上限的帧、消息未结束就开新消息。
// 没实现（P0 不需要，写清楚免得被当成"已完成"）：扩展协商（permessage-deflate）、
// 子协议、客户端角色（本服务端只做 server side）。

const wsGUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

const (
	opContinuation byte = 0x0
	opText         byte = 0x1
	opBinary       byte = 0x2
	opClose        byte = 0x8
	opPing         byte = 0x9
	opPong         byte = 0xA

	maxHandshakeBytes = 16 << 10
	// maxControlPayload 控制帧载荷上限（RFC6455 §5.5）。超过这个长度的 ping/close
	// 一定是恶意或损坏的输入：放大它等于给对端一个「用 ping 撑爆服务端内存」的口子。
	maxControlPayload = 125

	// closeNormal 是我们主动关闭时发的状态码（1000 Normal Closure）。
	closeNormal uint16 = 1000
)

// opControlMask 帧头里「这是控制帧」的判定位（opcode & 0x08）。
const opControlMask byte = 0x08

// WSOptions 握手与帧限制。
type WSOptions struct {
	MaxMessageBytes int
	// AllowedOrigins 为空表示不校验 Origin（本机联调/脚本用）。
	AllowedOrigins []string
}

type wsConn struct {
	rwc    io.ReadWriteCloser
	reader *bufio.Reader
	max    int

	writer frameWriter // 组帧 + 写锁（与客户端角色共用，见 ws_frame.go）
	state  closer

	// closeOnce 保证「关闭序列」整体只执行一次（发 close 帧 + 关底层连接）。
	// 与 state.markClosed() 的分工：state 负责「后续写立即失败」的闸门，
	// closeOnce 负责「关闭动作只有一次」——两者正交，都是关闭语义的正确性前提。
	closeOnce sync.Once
	closeErr  error
}

// RemoteAddr 转交承载层的真实远端地址，供上层（限流）当键使用。
func (c *wsConn) RemoteAddr() net.Addr {
	if ra, ok := c.rwc.(remoteAddrer); ok {
		return ra.RemoteAddr()
	}
	return nil
}

// SetReadDeadline / SetWriteDeadline 转发到底层连接（若支持）。上层用它做空闲/写超时。
func (c *wsConn) SetReadDeadline(at time.Time) error { return forwardReadDeadline(c.rwc, at) }

func (c *wsConn) SetWriteDeadline(at time.Time) error { return forwardWriteDeadline(c.rwc, at) }

// NewWebSocketServer 完成握手并返回可用的 Conn（失败时连接已关闭）。
func NewWebSocketServer(rwc io.ReadWriteCloser, cfg WSOptions) (Conn, error) {
	max := cfg.MaxMessageBytes
	if max <= 0 {
		max = DefaultMaxMessageBytes
	}
	reader := bufio.NewReaderSize(rwc, 4096)
	headers, err := readHandshake(reader)
	if err != nil {
		// 关闭失败也要并进返回值：否则「握手失败」这一条线索会掩盖「关不掉连接」。
		return nil, errors.Join(err, rwc.Close())
	}
	if err := validateHandshake(headers, cfg.AllowedOrigins); err != nil {
		if rejectErr := writeHandshakeRejection(rwc, 400, "Bad Request"); rejectErr != nil {
			err = errors.Join(err, rejectErr)
		}
		return nil, errors.Join(err, rwc.Close())
	}
	accept := acceptKey(headers["sec-websocket-key"])
	response := "HTTP/1.1 101 Switching Protocols\r\n" +
		"Upgrade: websocket\r\n" +
		"Connection: Upgrade\r\n" +
		"Sec-WebSocket-Accept: " + accept + "\r\n\r\n"
	if _, err := rwc.Write([]byte(response)); err != nil {
		return nil, errors.Join(fmt.Errorf("%w: %v", ErrHandshake, err), rwc.Close())
	}
	return &wsConn{rwc: rwc, reader: reader, max: max}, nil
}

func acceptKey(clientKey string) string {
	sum := sha1.Sum([]byte(clientKey + wsGUID))
	return base64.StdEncoding.EncodeToString(sum[:])
}

// readLineLimited 读一行（含换行），总字节数不超过 limit。
//
// 用 ReadSlice 循环而不是 ReadString：后者在无换行的超长输入上会无界扩容，
// maxHandshakeBytes 只是缓冲区大小，拦不住单行累计长度（S-11）。
func readLineLimited(reader *bufio.Reader, limit int) (string, error) {
	if limit <= 0 {
		return "", ErrHandshake
	}
	var line []byte
	for {
		chunk, err := reader.ReadSlice('\n')
		if len(line)+len(chunk) > limit {
			return "", ErrHandshake
		}
		line = append(line, chunk...)
		if err == nil {
			return string(line), nil
		}
		if err != bufio.ErrBufferFull {
			return "", err
		}
	}
}

// readHandshake 读出请求行 + 头部（最多 maxHandshakeBytes），返回小写键的头部表。
func readHandshake(reader *bufio.Reader) (map[string]string, error) {
	headers := make(map[string]string)
	total := 0
	readLine := func() (string, error) {
		if total >= maxHandshakeBytes {
			return "", ErrHandshake
		}
		line, err := readLineLimited(reader, maxHandshakeBytes-total)
		if err != nil {
			if errors.Is(err, ErrHandshake) {
				return "", ErrHandshake
			}
			return "", fmt.Errorf("%w: %v", ErrHandshake, err)
		}
		total += len(line)
		return strings.TrimRight(line, "\r\n"), nil
	}

	requestLine, err := readLine()
	if err != nil {
		return nil, err
	}
	if !strings.HasPrefix(requestLine, "GET ") {
		return nil, fmt.Errorf("%w: 不是 GET 请求：%q", ErrHandshake, requestLine)
	}
	for {
		line, err := readLine()
		if err != nil {
			return nil, err
		}
		if line == "" {
			break
		}
		index := strings.Index(line, ":")
		if index <= 0 {
			return nil, fmt.Errorf("%w: 非法头部 %q", ErrHandshake, line)
		}
		key := strings.ToLower(strings.TrimSpace(line[:index]))
		value := strings.TrimSpace(line[index+1:])
		headers[key] = value
	}
	return headers, nil
}

func validateHandshake(headers map[string]string, allowedOrigins []string) error {
	if !strings.Contains(strings.ToLower(headers["upgrade"]), "websocket") {
		return fmt.Errorf("%w: 缺少 Upgrade: websocket", ErrHandshake)
	}
	if !strings.Contains(strings.ToLower(headers["connection"]), "upgrade") {
		return fmt.Errorf("%w: 缺少 Connection: Upgrade", ErrHandshake)
	}
	if headers["sec-websocket-version"] != "13" {
		return fmt.Errorf("%w: 只支持 Sec-WebSocket-Version: 13，收到 %q", ErrHandshake,
			headers["sec-websocket-version"])
	}
	if headers["sec-websocket-key"] == "" {
		return fmt.Errorf("%w: 缺少 Sec-WebSocket-Key", ErrHandshake)
	}
	if len(allowedOrigins) > 0 {
		origin := headers["origin"]
		allowed := false
		for _, candidate := range allowedOrigins {
			if strings.EqualFold(candidate, origin) {
				allowed = true
				break
			}
		}
		if !allowed {
			return fmt.Errorf("%w: Origin %q 不在白名单", ErrHandshake, origin)
		}
	}
	return nil
}

func writeHandshakeRejection(rwc io.WriteCloser, code int, reason string) error {
	_, err := rwc.Write([]byte(fmt.Sprintf("HTTP/1.1 %d %s\r\nConnection: close\r\n\r\n", code, reason)))
	return err
}

// ReadMessage 拼出一条完整消息（自动处理 ping/pong 与分片）。
func (c *wsConn) ReadMessage() ([]byte, error) {
	var message []byte
	started := false
	for {
		fin, opcode, payload, err := c.readFrame()
		if err != nil {
			return nil, err
		}
		switch opcode {
		case opPing:
			// 原样回显载荷（≤125 字节由 readFrame 保证）：RTT / 心跳探针靠它对齐。
			if err := c.writeFrame(opPong, payload); err != nil {
				return nil, err
			}
			continue
		case opPong:
			continue
		case opClose:
			if err := validateClosePayload(payload); err != nil {
				return nil, err
			}
			// 回显对端的状态码完成关闭握手；写失败必须上报，不然对端会一直等 close。
			if err := c.writeFrame(opClose, payload); err != nil {
				return nil, err
			}
			return nil, io.EOF
		case opText, opBinary:
			if started {
				return nil, fmt.Errorf("%w: 上一条消息未结束就来了新的起始帧", ErrBadFrame)
			}
			message = append(message, payload...)
			started = true
		case opContinuation:
			if !started {
				return nil, fmt.Errorf("%w: 收到 continuation 但没有起始帧", ErrBadFrame)
			}
			message = append(message, payload...)
		default:
			return nil, fmt.Errorf("%w: 未知 opcode 0x%X", ErrBadFrame, opcode)
		}
		if len(message) > c.max {
			return nil, ErrTooLarge
		}
		if fin {
			out := make([]byte, len(message))
			copy(out, message)
			return out, nil
		}
	}
}

// validateClosePayload 校验 close 帧（RFC6455 §5.5.1 / §7.4）。
//
// 合法只有三种：空载荷、2 字节合法状态码、2 字节状态码 + UTF-8 原因（原因内容不解析）。
// 1 字节载荷或保留码（1004/1005/1006、<1000、1015..2999）一律判协议错误。
func validateClosePayload(payload []byte) error {
	switch len(payload) {
	case 0:
		return nil
	case 1:
		return fmt.Errorf("%w: close 载荷只有 1 字节（状态码必须 2 字节）", ErrBadFrame)
	}
	code := binary.BigEndian.Uint16(payload[:2])
	if !validCloseCode(code) {
		return fmt.Errorf("%w: 非法 close 状态码 %d", ErrBadFrame, code)
	}
	return nil
}

// validCloseCode 报告状态码是否是允许出现在 wire 上的 close code。
func validCloseCode(code uint16) bool {
	switch {
	case code >= 1000 && code <= 1003: // 1000 normal / 1001 going away / 1002 protocol / 1003 unsupported
		return true
	case code >= 1007 && code <= 1014: // 1007..1011 RFC 定义；1012..1014 IANA 注册（重启/稍后再试）
		return true
	case code >= 3000 && code <= 4999: // 应用私有区间
		return true
	}
	return false
}

func (c *wsConn) readFrame() (bool, byte, []byte, error) {
	var header [2]byte
	if _, err := io.ReadFull(c.reader, header[:]); err != nil {
		if err == io.ErrUnexpectedEOF {
			return false, 0, nil, ErrBadFrame
		}
		return false, 0, nil, err
	}
	fin := header[0]&0x80 != 0
	if header[0]&0x70 != 0 {
		return false, 0, nil, fmt.Errorf("%w: RSV 位非 0（不支持扩展）", ErrBadFrame)
	}
	opcode := header[0] & 0x0F
	masked := header[1]&0x80 != 0

	length, err := DecodeFrameLength(c.reader, header[1]&0x7F)
	if err != nil {
		return false, 0, nil, err
	}

	// 控制帧（close/ping/pong）必须 FIN=1 且载荷 ≤125（RFC6455 §5.5）。
	// 检查放在长度解析之后：127 编码的「控制帧」在这里就会被挡掉，不会先分配缓冲。
	if opcode&opControlMask != 0 {
		if !fin {
			return false, 0, nil, fmt.Errorf("%w: 控制帧不允许分片（opcode 0x%X 的 FIN=0）", ErrBadFrame, opcode)
		}
		if length > maxControlPayload {
			return false, 0, nil, fmt.Errorf("%w: 控制帧载荷 %d 字节超过上限 %d", ErrBadFrame, length, maxControlPayload)
		}
	}

	if !masked {
		return false, 0, nil, fmt.Errorf("%w: 客户端帧必须掩码", ErrBadFrame)
	}
	if length > uint64(c.max) {
		return false, 0, nil, ErrTooLarge
	}

	var mask [4]byte
	if _, err := io.ReadFull(c.reader, mask[:]); err != nil {
		return false, 0, nil, ErrBadFrame
	}
	payload := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(c.reader, payload); err != nil {
			return false, 0, nil, ErrBadFrame
		}
		for index := range payload {
			payload[index] ^= mask[index%4]
		}
	}
	return fin, opcode, payload, nil
}

// WriteMessage 以二进制帧发送（载荷是 JSON 字节，不必声明为 text）。
func (c *wsConn) WriteMessage(payload []byte) error {
	if len(payload) > c.max {
		return ErrTooLarge
	}
	return c.writeFrame(opBinary, payload)
}

// writeFrame 写一个数据帧：闸门检查与写帧在 frameWriter 的同一把锁内完成
// （分开做会留下「过了闸门但还没写」的窗口，Close 的 close 帧可以插进来）。
func (c *wsConn) writeFrame(opcode byte, payload []byte) error {
	return c.writer.write(c.rwc, c.state.beginWrite, opcode, payload, nil)
}

// writeFrameClosing 组帧并写出，**不**检查「已关闭」闸门——**仅供 Close 的关闭序列使用**。
//
// 为什么必须绕过闸门（QA B-P2-2 的正解是「顺序」，不是「绕过校验」）：
// 关闭序列的正确顺序是「先关闸 → 再发 close 帧 → 最后关底层连接」。
//   - 先关闸（markClosed）：此后任何 WriteMessage 立刻 ErrClosed，不会有人再往这条连接里
//     塞数据帧 —— 否则会出现「close 帧之后还有 data 帧」的协议违规；
//   - 但 close 帧本身必须在关闸**之后**才发，所以它必须走一个不看闸门的写入口。
//
// 这不是「绕开并发保护」：本函数与 writeFrame 一样持 writeMu，帧不会交织；
// 它跳过的只是上面那个「是否已关闭」的一次性判断，而该判断正是要挡的东西。
func (c *wsConn) writeFrameClosing(opcode byte, payload []byte) error {
	// gate 传 nil：关闭动作本身必须能穿过自己刚放下的闸门（顺序见 Close 的注释）。
	// 服务端→客户端不掩码（RFC6455 §5.1），所以 mask 也传 nil。
	return c.writer.write(c.rwc, nil, opcode, payload, nil)
}

// Close 先发 close(1000) 完成关闭握手，再关底层连接（QA F3）。
//
// 第一版是 `_ = c.writeFrame(opClose, nil); return c.rwc.Close()`：
// markClosed 已把闸门放下，writeFrame → beginWrite 直接返回 ErrClosed，
// 而错误被 `_ =` 吞掉 —— close 帧根本没发出去，对端只能看到 TCP RST/EOF，
// 日志里也没有任何线索。缺陷的根因是**顺序**（先置 closed 再发帧），
// 不是「缺少一个绕过闸门的写入口」。
//
// 现在把顺序摆正（QA B-P2-2 / team-lead 裁决）：
//  1. markClosed() 先关闸 —— 此后任何 WriteMessage 立刻 ErrClosed，
//     保证 close 帧之后不会再有数据帧（否则是协议违规）；
//  2. 再用 writeFrameClosing 发 close(1000) —— 它持 writeMu（帧不会交织），
//     跳过已关闭检查，正是为了让「关闭动作本身」能穿过自己刚刚放下的闸门；
//  3. 最后关底层连接。
//
// 幂等与错误传递：
//   - 整个序列由 closeOnce 保护，无论调用几次、并发调用都只执行一次；
//   - 发送失败与关闭失败都 Join 进 closeErr 返回（禁止 `_ =`），
//     后续调用返回同一份结果 —— 让「发不出去」这件事不会被第二次 Close 抹成 nil。
func (c *wsConn) Close() error {
	c.closeOnce.Do(func() {
		c.state.markClosed()
		sendErr := c.writeFrameClosing(opClose, closePayload(closeNormal))
		if sendErr != nil {
			sendErr = fmt.Errorf("wire: ws send close frame: %w", sendErr)
		}
		c.closeErr = errors.Join(sendErr, c.rwc.Close())
	})
	return c.closeErr
}

// closePayload 组 close 帧载荷：2 字节大端状态码（空原因）。
func closePayload(code uint16) []byte {
	payload := make([]byte, 2)
	binary.BigEndian.PutUint16(payload, code)
	return payload
}
