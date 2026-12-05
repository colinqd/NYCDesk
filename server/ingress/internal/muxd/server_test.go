package muxd

import (
	"context"
	"io"
	"log"
	"net"
	"strings"
	"sync"
	"testing"
	"time"
)

// logSink 收 muxd 的日志行，用来断言 route= 那几行真的打出来了。
//
// 为什么断言日志：线上排查这类入口全靠 `route=` 行区分"连上了但走错后端"与"根本没连上"。
// 只断言字节通道会让"三条路由都写错成同一条"在测试里照样绿（三个假后端都是回显）。
type logSink struct {
	mu    sync.Mutex
	lines []string
}

func (s *logSink) Write(p []byte) (int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.lines = append(s.lines, string(p))
	return len(p), nil
}

func (s *logSink) find(substr string) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, line := range s.lines {
		if strings.Contains(line, substr) {
			return true
		}
	}
	return false
}

// tagBackend 起一个"先回一个标签、然后原样回显"的后端：标签证明这条连接确实走到了它。
//
// 停的时候必须**先关掉所有已接的连接**再等 goroutine：只关监听的话，回显 goroutine 仍
// 阻塞在 io.Copy 上，wg.Wait() 会永远不返回——单测失败时整包挂住，看起来像"测试卡死"，
// 实际是夹具在等一个没人关的连接（2026-12-04 实测：变异注入后 go test 挂到超时）。
func tagBackend(t *testing.T, tag string) (addr string, stop func()) {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("起 %s 后端失败：%v", tag, err)
	}
	var mu sync.Mutex
	conns := make(map[net.Conn]struct{})
	var wg sync.WaitGroup
	go func() {
		for {
			conn, err := listener.Accept()
			if err != nil {
				return
			}
			mu.Lock()
			conns[conn] = struct{}{}
			mu.Unlock()
			wg.Add(1)
			go func() {
				defer wg.Done()
				defer conn.Close()
				defer func() {
					mu.Lock()
					delete(conns, conn)
					mu.Unlock()
				}()
				_, _ = conn.Write([]byte(tag + "\n"))
				_, _ = io.Copy(conn, conn)
			}()
		}
	}()
	return listener.Addr().String(), func() {
		_ = listener.Close()
		mu.Lock()
		for conn := range conns {
			_ = conn.Close()
		}
		mu.Unlock()
		wg.Wait()
	}
}

func TestServerRoutesToThreeBackends(t *testing.T) {
	relayAddr, stopRelay := tagBackend(t, "relay")
	defer stopRelay()
	tunnelAddr, stopTunnel := tagBackend(t, "tunnel")
	defer stopTunnel()
	signalingAddr, stopSignaling := tagBackend(t, "signaling")
	defer stopSignaling()

	sink := &logSink{}
	server, err := New(Config{
		Listen:       "127.0.0.1:0",
		Signaling:    signalingAddr,
		Tunnel:       tunnelAddr,
		SNIPrefix:    "nycdesk-tunnel.",
		Relay:        relayAddr,
		SniffTimeout: 2 * time.Second,
		DialTimeout:  2 * time.Second,
		Logger:       log.New(sink, "", 0),
	})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})
	go func() {
		_ = server.Run(ctx)
		close(done)
	}()
	defer func() {
		cancel()
		<-done
	}()
	entry := server.Addr().String()

	// 每条连接都：读标签 → 断言是预期后端 → 回写一段字节并收到同样的字节
	// （证明**双向**都通，而不只是后端能说话）。
	cases := []struct {
		name    string
		payload string
		wantTag string
		reason  string
	}{
		{"relay prelude", "NYCDESK-RELAY/1 viewer sess-1 token\n", "relay", "route=relay"},
		{"tunnel sni", string(buildClientHello("nycdesk-tunnel.example.com")), "tunnel", "route=tunnel"},
		{"signaling sni", string(buildClientHello("signal.example.com")), "signaling", "route=signaling"},
	}
	for _, c := range cases {
		// 每条用例包一层函数：t.Fatalf 会跳过本层后续语句，包起来才能保证 conn.Close() 一定执行。
		// 不关连接的后果不是"少一条清理"，而是 shutdown 永远等不完（muxd 在等这条连接的对端读走），
		// 整包挂到超时——失败信息被一个"卡死"盖住（2026-12-04 实测）。
		func() {
			conn, err := net.DialTimeout("tcp", entry, 2*time.Second)
			if err != nil {
				t.Fatalf("%s：连入口失败 %v", c.name, err)
			}
			defer conn.Close()
			_ = conn.SetDeadline(time.Now().Add(3 * time.Second))
			if _, err := conn.Write([]byte(c.payload)); err != nil {
				t.Fatalf("%s：写入口失败 %v", c.name, err)
			}
			buf := make([]byte, 64)
			n, err := conn.Read(buf)
			if err != nil {
				t.Fatalf("%s：读标签失败 %v", c.name, err)
			}
			if !strings.Contains(string(buf[:n]), c.wantTag) {
				t.Fatalf("%s：走到了 %q，期望 %q", c.name, string(buf[:n]), c.wantTag)
			}
			// 必须把两次读到的字节**累积**起来再判：TCP 会把后端标签与前导的回显塞进同一次 Read，
			// 只读一次就断言"前导到了后端"会随时序时灵时不灵（2026-12-04 实测撞到过一次）。
			if _, err := conn.Write([]byte("ping\n")); err != nil {
				t.Fatalf("%s：回写失败 %v", c.name, err)
			}
			collected := string(buf[:n])
			echo := make([]byte, 128)
			for !strings.Contains(collected, "ping") {
				en, err := conn.Read(echo)
				if err != nil {
					t.Fatalf("%s：读回显失败 %v（已收到 %q）", c.name, err, collected)
				}
				collected += string(echo[:en])
			}
			if c.wantTag == "relay" && !strings.Contains(collected, strings.TrimSpace(c.payload)) {
				t.Fatalf("中继前导没有原样到达后端：%q", collected)
			}
		}()
	}

	// 日志断言放在最后：三条连接都跑完了，行一定都在。
	for _, c := range cases {
		if !sink.find(c.reason) {
			t.Fatalf("日志里没有 %s 这一行（线上排查全靠它）", c.reason)
		}
	}
	if !sink.find("event=muxd_ready") {
		t.Fatalf("启动日志缺 muxd_ready（不知道入口到底监听在哪）")
	}
}

func TestServerRejectsRelayWhenUnconfigured(t *testing.T) {
	signalingAddr, stopSignaling := tagBackend(t, "signaling")
	defer stopSignaling()
	sink := &logSink{}
	server, err := New(Config{
		Listen:       "127.0.0.1:0",
		Signaling:    signalingAddr,
		SniffTimeout: 2 * time.Second,
		Logger:       log.New(sink, "", 0),
	})
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})
	go func() {
		_ = server.Run(ctx)
		close(done)
	}()
	defer func() {
		cancel()
		<-done
	}()

	conn, err := net.DialTimeout("tcp", server.Addr().String(), 2*time.Second)
	if err != nil {
		t.Fatalf("连入口失败 %v", err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(3 * time.Second))
	if _, err := conn.Write([]byte("NYCDESK-RELAY/1 viewer sess token\n")); err != nil {
		t.Fatalf("写失败 %v", err)
	}
	// 没配中继后端：入口必须关连接，而不是把前导送给信令后端（那会把一条中继会话
	// 伪装成"信令协议错了"，排查方向直接跑偏）。
	if _, err := conn.Read(make([]byte, 8)); err == nil {
		t.Fatalf("没配中继时入口不该给任何回应")
	}
	deadline := time.Now().Add(2 * time.Second)
	for !sink.find("reason=backend_unconfigured") && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	if !sink.find("reason=backend_unconfigured") {
		t.Fatalf("日志里缺 reason=backend_unconfigured")
	}
}

func TestNewValidatesTunnelPairing(t *testing.T) {
	if _, err := New(Config{Listen: "127.0.0.1:0", Signaling: "127.0.0.1:1", Tunnel: "127.0.0.1:2"}); err == nil {
		t.Fatalf("配了 -tunnel 却没给 -sni-prefix 必须拒绝启动")
	}
	if _, err := New(Config{Listen: "127.0.0.1:0", Signaling: "127.0.0.1:1", SNIPrefix: "nycdesk-tunnel."}); err == nil {
		t.Fatalf("配了 -sni-prefix 却没给 -tunnel 必须拒绝启动")
	}
	if _, err := New(Config{Listen: "127.0.0.1:0"}); err == nil {
		t.Fatalf("没有信令后端的入口没有意义，必须拒绝启动")
	}
}
