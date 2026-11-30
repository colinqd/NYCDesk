package e2e

import (
	"fmt"
	"strings"
	"testing"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// 本文件在**真子进程**上验收单来源失败限流的临时放行开关（-lookup-fail-limit）。
//
// 为什么不在 internal/app 里测：flag → Config → registry 这条链只有 argv 能证明。
// 进程内测试直接写 Options，改完 flag 忘了接 Config 也照样绿 —— 而"flag 没接线"
// 恰恰是这类开关最可能的失败形态（运维敲了 -lookup-fail-limit 0，服务器当他没敲）。

// TestRealProcessLookupFailLimit 覆盖一放一收：关掉限流后同源可无限失败；默认值必须拦住。
func TestRealProcessLookupFailLimit(t *testing.T) {
	t.Run("relaxed", func(t *testing.T) {
		server := startRealServer(t, "-lookup-fail-limit", "0")
		assertLogLine(t, serverLog(t, server), "lookup_fail_limit=0 (disabled, INSECURE)", "限流已关闭")

		client := harness.Dial(t, server.addr)
		const requester = "203.0.113.250:9000"
		// 每次换一个码值：本用例要隔离的是 IP 限流，不是单码节流（那是另一个维度）。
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
	})

	t.Run("default", func(t *testing.T) {
		server := startRealServer(t)
		assertLogLine(t, serverLog(t, server), "lookup_fail_limit=10", "默认限流上限")

		client := harness.Dial(t, server.addr)
		const requester = "203.0.113.251:9000"
		// 默认 10 次/窗口：第 11 次必须被拒。与上一条成对 —— 只有"关掉才放行"才是真接线。
		for attempt := 0; attempt < 10; attempt++ {
			client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{
				Code:          fmt.Sprintf("%06d", 500000+attempt),
				RequesterAddr: requester,
			})
			body := harness.Decode[protocol.SignalingError](t, client.Recv())
			if body.Code != string(protocol.ErrorPairCodeInvalid) {
				t.Fatalf("第 %d 次失败应为 PAIR_CODE_INVALID，实际 %q", attempt+1, body.Code)
			}
		}
		client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "600000", RequesterAddr: requester})
		body := harness.Decode[protocol.SignalingError](t, client.Recv())
		if body.Code != string(protocol.ErrorRateLimited) {
			t.Fatalf("超过默认上限应返回 RATE_LIMITED，实际 %q", body.Code)
		}
	})
}

// assertLogLine 断言启动日志里出现某一段。
func assertLogLine(t *testing.T, logText, want, what string) {
	t.Helper()
	if !strings.Contains(logText, want) {
		t.Fatalf("%s：启动日志里没有 %q，实际：\n%s", what, want, logText)
	}
}

// serverLog 取子进程当前的日志文本（代码_ttl 那类断言也走这里）。
func serverLog(t *testing.T, server *realServer) string {
	t.Helper()
	return server.logText(t)
}
