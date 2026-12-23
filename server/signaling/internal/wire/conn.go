// Package wire 是信令的传输层：一条消息一条消息地收发，与具体承载（NDJSON / WebSocket）无关。
//
// 为什么分成 Conn 接口 + 两个实现：
//   - 本机双进程联调用 NDJSON（可直接用 nc/脚本看日志）；
//   - 真实部署走 WebSocket。上层（app/registry）只认 Conn，换承载不改业务代码。
//
// 纪律：只用 Go 标准库。D4 明确要求自实现 RFC6455 最小服务端（gorilla/websocket 需要联网 go get，
// 本机禁网），因此 ws.go 里的帧编解码是手写的，并用单测覆盖「分片/掩码/超长/ping-pong」四条路径。
package wire

import (
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
	"time"
)

// 传输层错误。上层只需要区分「对端关了」「消息太大」「对端破坏协议」三类。
var (
	ErrClosed    = errors.New("wire: connection closed")
	ErrTooLarge  = errors.New("wire: message too large")
	ErrBadFrame  = errors.New("wire: malformed frame")
	ErrHandshake = errors.New("wire: websocket handshake failed")
)

// DefaultMaxMessageBytes 单条消息上限 1MiB：信令消息都是小 JSON（候选/错误码），
// 超过这个量级一定是异常输入，早拒绝比后面 OOM 好。
const DefaultMaxMessageBytes = 1 << 20

// Conn 一条连接的消息通道（不是字节流：上层不关心分帧细节）。
type Conn interface {
	// ReadMessage 返回一条完整消息的载荷（不含承载层的换行/帧头）。
	// 正常关闭返回 io.EOF；协议错误返回 ErrBadFrame 等。
	ReadMessage() ([]byte, error)
	// WriteMessage 写一条完整消息；内部保证不被并发写打散。
	WriteMessage(payload []byte) error
	Close() error
}

// remoteAddrer 是承载层可选实现的能力：交出真实远端地址。
//
// 不进 Conn 接口：单测与脚本用的内存 Conn 没有远端端点，硬塞进接口只会逼所有夹具
// 返回一个假地址。上层拿不到时退化为共享桶（见 app.remoteSource）。
type remoteAddrer interface {
	RemoteAddr() net.Addr
}

// closer 是两个 Conn 实现（NDJSON / WebSocket）共用的「幂等关闭 + 关闭态查询」。
//
// 为什么单独抽出来：关闭逻辑（加锁 → 判断已关 → 置位 → 释放底层连接）在两个实现里
// 逐行相同，而这种「结构级复制」正是 §3.5 复制门禁（>3% 失败）要抓的东西。
// 抽成一个 20 行的类型，两个实现各嵌入一次，关闭语义从此只有一份定义。
type closer struct {
	mu     sync.Mutex
	closed bool
}

// beginWrite 在连接已关闭时返回 ErrClosed，供 WriteMessage 早退。
func (c *closer) beginWrite() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return ErrClosed
	}
	return nil
}

// markClosed 由 Close 调用：首次返回 true（调用方继续做真正的关闭动作），
// 重复调用返回 false（调用方直接返回 nil，保证 Close 幂等）。
func (c *closer) markClosed() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return false
	}
	c.closed = true
	return true
}

// writeFully 把一整帧写到承载层，并把错误包上可读前缀（"ws write" / "ndjson write"）。
//
// 两个实现的「上写锁 → Write → 包装错误」完全同构，抽出来后 Close/WriteMessage 只剩
// 「组帧」这一件真正不同的事，复制门禁也就不会再点到这段。
func writeFully(w io.Writer, data []byte, transport string) error {
	if _, err := w.Write(data); err != nil {
		return fmt.Errorf("wire: %s write: %w", transport, err)
	}
	return nil
}

// forwardReadDeadline / forwardWriteDeadline 把 deadline 转发到底层连接（若支持）。
//
// 为什么抽在 conn.go：NDJSON 与 WebSocket 两个承载的转发逻辑逐行相同，
// 留在各自文件里会被复制门禁抓成重复块；上层只关心「能不能设 deadline」。
func forwardReadDeadline(rwc any, at time.Time) error {
	if dc, ok := rwc.(interface{ SetReadDeadline(time.Time) error }); ok {
		return dc.SetReadDeadline(at)
	}
	return nil
}

func forwardWriteDeadline(rwc any, at time.Time) error {
	if dc, ok := rwc.(interface{ SetWriteDeadline(time.Time) error }); ok {
		return dc.SetWriteDeadline(at)
	}
	return nil
}
