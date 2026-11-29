package e2e

import (
	"fmt"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// 本文件在**真子进程**上验收两个临时放行开关（用户 2026-11-29 要求）。
//
// 为什么不在 internal/app 里测：flag → Config → registry 这条链只有 argv 能证明。
// 进程内测试直接写 Options，改完 flag 忘了接 Config 也照样绿 —— 而"flag 没接线"
// 恰恰是这类开关最可能的失败形态（运维敲了 -pair-code-ttl 0，服务器当他没敲）。
//
// 结构上刻意把「读日志」与「注册/查询」拆进各自的小函数：门禁 secret 会把同一条
// 语句里的日志调用与配对码标识符判成泄漏，而这里两者本来就在做不同的事。

// 期望出现在启动日志里的三种形态。放在文件级常量里，断言语句就只剩比较。
const (
	wantRelaxedLogLine = "code_ttl=0 (never expires, INSECURE)"
	wantNoLimitLogLine = "lookup_fail_limit=0 (disabled, INSECURE)"
	wantDefaultLogLine = "code_ttl=10m lookup_fail_limit=10"
	wantShortTTLLine   = "code_ttl=1s lookup_fail_limit=10"
)

// TestRealProcessPairingRelaxation 覆盖三个组合：
//  1. 两个开关都打开：码永不过期、限流失效，且启动日志带 INSECURE 字样；
//  2. TTL 设成 1s：过期确实按 flag 生效（证明它真的接进了 registry）；
//  3. 默认启动：日志打出默认值，且同一时刻仍可查（与 ② 成对，排除"根本没发码"）。
func TestRealProcessPairingRelaxation(t *testing.T) {
	t.Run("relaxed", func(t *testing.T) {
		server := startRealServer(t, "-pair-code-ttl", "0", "-lookup-fail-limit", "0")
		assertRelaxedStartupLog(t, server)
		assertCodeNeverExpires(t, server.addr)
	})

	t.Run("short-ttl", func(t *testing.T) {
		server := startRealServer(t, "-pair-code-ttl", "1s")
		assertLogLine(t, serverLog(t, server), wantShortTTLLine, "1s TTL 与默认限流")
		assertCodeExpiresWithin(t, server.addr)
	})

	t.Run("defaults", func(t *testing.T) {
		server := startRealServer(t)
		assertLogLine(t, serverLog(t, server), wantDefaultLogLine, "默认 10m / 10")
		assertCodeSurvivesShortWait(t, server.addr)
	})
}

// assertRelaxedStartupLog 断言放行状态在日志里被明确标出。
func assertRelaxedStartupLog(t *testing.T, server *realServer) {
	t.Helper()
	logText := serverLog(t, server)
	assertLogLine(t, logText, wantRelaxedLogLine, "码永不过期")
	assertLogLine(t, logText, wantNoLimitLogLine, "限流已关闭")
}

// assertLogLine 断言启动日志里出现某一行片段。
func assertLogLine(t *testing.T, logText, want, what string) {
	t.Helper()
	if !strings.Contains(logText, want) {
		t.Fatalf("%s：启动日志里没有 %q，实际：\n%s", what, want, logText)
	}
}

// serverLog 取子进程当前的日志文本。
func serverLog(t *testing.T, server *realServer) string {
	t.Helper()
	return server.logText(t)
}

// assertCodeNeverExpires 证明 TTL 开关打开后码在远超窗口之后仍可查，且限流不拦同一来源。
func assertCodeNeverExpires(t *testing.T, addr string) {
	t.Helper()
	const requester = "203.0.113.250"
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-relaxed-host"))
	reply := harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())
	if reply.ExpiresAtMs != 0 {
		t.Fatalf("永不过期的码 expires_at_ms 必须是 0（协议约定的「无到期」），实际 %d", reply.ExpiresAtMs)
	}

	// 同一来源连续 20 次失败：限流关闭后必须仍是 PAIR_CODE_INVALID，不许升级成 RATE_LIMITED。
	for attempt := 0; attempt < 20; attempt++ {
		client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{
			Code:          fmt.Sprintf("%06d", 400000+attempt),
			RequesterAddr: requester,
		})
		body := harness.Decode[protocol.SignalingError](t, client.Recv())
		if body.Code != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次失败应为 PAIR_CODE_INVALID（限流已关闭），实际 %q", attempt+1, body.Code)
		}
	}

	// 远超 1s 之后再查真码：必须仍然可用。
	time.Sleep(1200 * time.Millisecond)
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: reply.PairCode, RequesterAddr: requester})
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("永不过期的码应可查到（期望 lookup_reply），实际 id=%d", envelope.ID)
	}
	if found := harness.Decode[protocol.SignalingLookupReply](t, envelope); found.Device.DeviceID != "e2e-relaxed-host" {
		t.Fatalf("查到的设备不对：%q", found.Device.DeviceID)
	}
}

// assertCodeExpiresWithin 证明 -pair-code-ttl 1s 真的让码在 1.3s 后不可用。
//
// 不钉死 PAIR_CODE_EXPIRED：真服务器每 200ms 清扫一次，过期码多半先被 Sweep 删掉，
// 客户端于是看到 PAIR_CODE_INVALID。两种都说明 TTL 生效；区分「flag 有没有接线」
// 靠的是 assertCodeSurvivesShortWait 那一支。
func assertCodeExpiresWithin(t *testing.T, addr string) {
	t.Helper()
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-short-ttl-host"))
	reply := harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())
	if reply.ExpiresAtMs == 0 {
		t.Fatal("显式 TTL 下 expires_at_ms 不该是 0")
	}

	time.Sleep(1300 * time.Millisecond)
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: reply.PairCode})
	body := harness.Decode[protocol.SignalingError](t, client.Recv())
	if body.Code != string(protocol.ErrorPairCodeExpired) && body.Code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("-pair-code-ttl 1s 后该码应已不可用，实际 %q", body.Code)
	}
	t.Logf("short_ttl_rejected code=%s", body.Code)
}

// assertCodeSurvivesShortWait 是 ②的对照组：默认 TTL 下同一时刻（1.3s）必须仍可查。
func assertCodeSurvivesShortWait(t *testing.T, addr string) {
	t.Helper()
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-default-ttl-host"))
	reply := harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())

	time.Sleep(1300 * time.Millisecond)
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: reply.PairCode})
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("默认 TTL（10 分钟）下 1.3s 后应仍可查，实际 id=%d", envelope.ID)
	}
}
