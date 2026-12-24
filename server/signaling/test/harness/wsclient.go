// ws 承载的夹具：把 wire 的生产级 WebSocket 客户端接到 harness.Client 上。
//
// 历史：第一版这里是一份 200 行的「测试专用 ws 客户端」。F4 要求 `--transport ws`
// 也能在**真实二进制**上跑（QA F11 的冒烟 ws 一轮），而 signtool 必须能说 ws，
// 于是这份实现搬进了 internal/wire（ws_client.go），夹具只保留适配层。
//
// 纪律：这里不再自己组帧/解析帧——夹具一旦有自己的帧实现，就会出现
// 「夹具的 bug 与实现的 bug 互相抵消」这种最难查的局面（QA 对 ws 测试提的同一顾虑）。

package harness

import (
	"io"
	"net"
	"testing"
	"time"

	"nycdesk/signaling/internal/wire"
)

// DialWS 连上 addr 完成 ws 握手，返回与 NDJSON 同构的 Client。
//
// 底层 TCP 连接保留在 Client.NetConn 里：HalfClose（验证「客户端断开 → 服务端收尾」）
// 必须拿到 *net.TCPConn 才能只关写方向，否则观察不到服务端的回关行为。
func DialWS(t *testing.T, addr string) *Client {
	t.Helper()
	netConn := dialTCP(t, addr)
	conn, err := wire.NewWebSocketClient(netConn, wire.WSClientOptions{Host: addr})
	if err != nil {
		t.Fatalf("ws 握手 %s 失败：%v", addr, err)
	}
	client := &Client{t: t, NetConn: netConn, Conn: conn}
	t.Cleanup(func() { _ = client.Conn.Close() })
	return client
}

// AssertHalfOpenWSHandshakeClosed 发半截 WS 握手，断言服务端在 deadline 内关闭连接。
//
// 为什么抽到 harness：进程内（internal/app）与真子进程（test/e2e）都要验同一条
// 慢握手超时路径，各写一份会被 dup 门禁判成重复块，且两份断言迟早漂移。
func AssertHalfOpenWSHandshakeClosed(t *testing.T, addr string, deadline time.Duration) {
	t.Helper()
	raw, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer raw.Close()
	if _, err := io.WriteString(raw, "GET /signaling HTTP/1.1\r\nHost: x\r\n"); err != nil {
		t.Fatalf("写半截握手失败：%v", err)
	}
	_ = raw.SetReadDeadline(time.Now().Add(deadline))
	if _, err := raw.Read(make([]byte, 1)); err == nil {
		t.Fatal("半截 WS 握手没有被关闭")
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatalf("半截 WS 握手在 %s 内没有被关闭（读超时而不是 EOF）", deadline)
	}
}
