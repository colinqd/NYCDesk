package app_test

import (
	"encoding/json"
	"log"
	"net"
	"net/http"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// R-26：信令必须给出连接数上限，且超限只影响新连接，不能连健康检查一起拖死。
//
// 为什么这条要在真 TCP 上验：超限的判据是「accept 之后、登记之前」，纯函数测不到
// "连接到底被关了没有"。反过来，健康检查的可用性也只能用一次真的 GET 证明——
// 之前 hook 只是启动日志里的一行字符串（W1.6 以前），很容易退回那种假接口。
func TestMaxConnsRejectsExcessConnectionAndKeepsHookUsable(t *testing.T) {
	var logs lockedLogBuffer
	hookReady := make(chan net.Addr, 1)
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(&logs, "", 0)
		cfg.MaxConns = 2
		cfg.HookAddr = "127.0.0.1:0"
		cfg.HookReady = func(a net.Addr) { hookReady <- a }
	})

	// 两条连接占满上限。harness.Dial 用的是真 TCP + NDJSON，登记发生在 Accept 之后。
	first := harness.Dial(t, addr)
	second := harness.Dial(t, addr)
	// 占位：让 accept 循环先跑过这两条（否则第三条可能抢在登记之前）。
	if err := first.Conn.WriteMessage([]byte(`{}`)); err != nil {
		t.Fatalf("占位写失败：%v", err)
	}
	if err := second.Conn.WriteMessage([]byte(`{}`)); err != nil {
		t.Fatalf("占位写失败：%v", err)
	}
	// 两条都会被当成非法封装回一条错误：收到回包即证明它们已经登记在册。
	first.Recv()
	second.Recv()

	third, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("第三条连接在 TCP 层应当能建立（超限是应用层拒绝）：%v", err)
	}
	defer func() { _ = third.Close() }()
	_ = third.SetReadDeadline(time.Now().Add(3 * time.Second))
	if n, readErr := third.Read(make([]byte, 1)); readErr == nil {
		t.Fatalf("超限连接必须被服务端关闭，实际读到 %d 字节", n)
	} else if netErr, ok := readErr.(net.Error); ok && netErr.Timeout() {
		t.Fatal("超限连接没有被关闭（读超时而不是 EOF）——上限根本没生效")
	}

	// 健康检查走独立监听：主入口满了它也必须能用，否则"过载"会被运维读成"进程死了"。
	var hookAddr net.Addr
	select {
	case hookAddr = <-hookReady:
	case <-time.After(3 * time.Second):
		t.Fatal("hook 监听 3s 内没有就绪")
	}
	resp, err := http.Get("http://" + hookAddr.String() + "/healthz")
	if err != nil {
		t.Fatalf("超限时 /healthz 必须仍可访问：%v", err)
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("/healthz 状态码 = %d，期望 200", resp.StatusCode)
	}
	var payload struct {
		Status string `json:"status"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&payload); err != nil || payload.Status != "ok" {
		t.Fatalf("/healthz 不是 ok：%v / %q", err, payload.Status)
	}

	// 拒绝必须留痕（限速一行），否则运维只能看到"新连不上"而不知道为什么。
	deadline := time.Now().Add(2 * time.Second)
	for {
		if strings.Contains(logs.String(), "conn_rejected reason=max_conns") {
			break
		}
		if time.Now().After(deadline) {
			t.Fatalf("超限拒绝没有留日志；实际日志:\n%s", logs.String())
		}
		time.Sleep(20 * time.Millisecond)
	}
	if !strings.Contains(logs.String(), "conn_limit max_conns=2") {
		t.Fatalf("启动日志应报出生效的上限；实际日志:\n%s", logs.String())
	}
}

// R-13：指纹（code_sha8）默认**不进**失败日志——它只有 4 字节，而 6 位码只有 10^6 种，
// 拿到日志就能离线还原出码；PAIR_CODE_TAKEN / RATE_LIMITED 这两类失败打的还是**正确码**。
// 默认只留规范化后的长度；--log-code-digest 打开后才回到带指纹的形态（上一条用例）。
func TestRegistryFailureLogOmitsCodeDigestByDefault(t *testing.T) {
	var logs lockedLogBuffer
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(&logs, "", 0)
	})

	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "ZZZZZZ"})
	client.Recv()

	want := "lookup_failed code=PAIR_CODE_INVALID retry_after_ms=0 code_len=6"
	if !strings.Contains(logs.String(), want) {
		t.Fatalf("服务端日志缺少 %q；实际日志:\n%s", want, logs.String())
	}
	if strings.Contains(logs.String(), "code_sha8=") {
		t.Fatalf("默认配置下不许打指纹；实际日志:\n%s", logs.String())
	}
	if strings.Contains(logs.String(), "ZZZZZZ") {
		t.Fatalf("配对码原文不许进日志；实际日志:\n%s", logs.String())
	}
}
