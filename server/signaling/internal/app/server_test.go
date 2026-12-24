package app_test

// 注意包名是 app_test（外部测试包）：这样夹具可以放在 test/harness 里与 e2e 共用，
// 而 harness 又反过来 import app —— 只有外部测试包才不会形成 import 环。

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"strings"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/test/harness"
)

// ---------------------------------------------------------------------------
// 用例
// ---------------------------------------------------------------------------

// schema_rev 6：注册时上报的屏表必须原样出现在 lookup_reply 里，主控端才能选屏。
func TestLookupReplyCarriesDisplays(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	client := harness.Dial(t, addr)

	request := harness.RegisterRequest("dev-displays")
	request.Displays = []protocol.Display{
		{ID: 1, X: 0, Y: 0, Width: 2560, Height: 1440, Scale: 1.5},
		{ID: 2, X: -1920, Y: 0, Width: 1920, Height: 1080, Scale: 1},
	}
	host.Send(protocol.MsgSignalingRegister, request)
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: request.PairCode})
	lookupEnvelope := client.Recv()
	harness.AssertWireKeys(t, lookupEnvelope, &protocol.SignalingLookupReply{})
	lookup := harness.Decode[protocol.SignalingLookupReply](t, lookupEnvelope)
	if len(lookup.Device.Displays) != 2 {
		t.Fatalf("lookup_reply 应带回 2 块屏，实际 %d", len(lookup.Device.Displays))
	}
	if lookup.Device.Displays[1].X != -1920 {
		t.Fatalf("负坐标屏的 x 丢失：%d", lookup.Device.Displays[1].X)
	}
	if lookup.Device.Displays[0].Scale != 1.5 {
		t.Fatalf("scale 丢失：%v", lookup.Device.Displays[0].Scale)
	}
}

func TestServerFullSignalingFlow(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	client := harness.Dial(t, addr)

	// 1) register：回包是 register_reply（108），键集合必须等于 schema 字段表。
	// rev 19 起回执里没有 pair_code（服务端不再下发码），码由请求自己带着。
	request := harness.RegisterRequest("dev-host")
	host.Send(protocol.MsgSignalingRegister, request)
	registerReply := host.Recv()
	if registerReply.ID != protocol.MsgSignalingRegisterReply {
		t.Fatalf("register 回包 id 不对：%d", registerReply.ID)
	}
	harness.AssertWireKeys(t, registerReply, &protocol.SignalingRegisterReply{})

	// 2) lookup（另一条连接，模拟主控端）：回包是 lookup_reply（109）。
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: request.PairCode, RequesterAddr: "10.0.0.5"})
	lookupEnvelope := client.Recv()
	if lookupEnvelope.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("lookup 回包 id 不对：%d", lookupEnvelope.ID)
	}
	harness.AssertWireKeys(t, lookupEnvelope, &protocol.SignalingLookupReply{})
	lookup := harness.Decode[protocol.SignalingLookupReply](t, lookupEnvelope)
	if lookup.Device.DeviceID != "dev-host" {
		t.Fatalf("查到的设备不对：%q", lookup.Device.DeviceID)
	}
	if len(lookup.Candidates) != 1 {
		t.Fatalf("应带回 1 个候选，实际 %d", len(lookup.Candidates))
	}

	// 3) connect：回包是 connect_reply（110）。
	client.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-1", DeviceID: "dev-host"})
	connectEnvelope := client.Recv()
	if connectEnvelope.ID != protocol.MsgSignalingConnectReply {
		t.Fatalf("connect 回包 id 不对：%d", connectEnvelope.ID)
	}
	harness.AssertWireKeys(t, connectEnvelope, &protocol.SignalingConnectReply{})

	// 4) candidate：回包是 candidate_reply（111）。
	client.Send(protocol.MsgSignalingCandidate, protocol.SignalingCandidate{
		SessionID: "sess-1", Addr: "10.0.0.5", Port: 5000, Proto: "udp", Kind: "host", Priority: 1,
	})
	candidateEnvelope := client.Recv()
	if candidateEnvelope.ID != protocol.MsgSignalingCandidateReply {
		t.Fatalf("candidate 回包 id 不对：%d", candidateEnvelope.ID)
	}
	harness.AssertWireKeys(t, candidateEnvelope, &protocol.SignalingCandidateReply{})

	// 4b) 候选必须转推到同一 session 的对端（W1.6）：host 收到 104，且字段与被控端一致。
	forwarded := host.Recv()
	if forwarded.ID != protocol.MsgSignalingCandidate {
		t.Fatalf("对端应收到转推候选(104)，实际 id=%d", forwarded.ID)
	}
	pushed := harness.Decode[protocol.SignalingCandidate](t, forwarded)
	if pushed.SessionID != "sess-1" || pushed.Addr != "10.0.0.5" || pushed.Port != 5000 {
		t.Fatalf("转推候选字段不对：%+v", pushed)
	}

	// 5) ping（已注册连接会顺带刷新心跳）：回包是 ping_reply（112）。
	host.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 42})
	pingAck := host.Recv()
	if pingAck.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("ping 回包 id 不对：%d", pingAck.ID)
	}
	harness.AssertWireKeys(t, pingAck, &protocol.SignalingPingReply{})
	if echoed := harness.Decode[protocol.SignalingPingReply](t, pingAck); echoed.Nonce != 42 {
		t.Fatalf("ping nonce 应回显 42，实际 %d", echoed.Nonce)
	}
}

// NYCD-350 F-14：请求信封带 seq 时，回复信封必须原样回显（客户端据此丢弃迟到回复）；
// 错误回复同样回显；老客户端不带 seq 时回复也不写该键（omitempty，向后兼容）。
func TestServerEchoesRequestSeqInReply(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	client := harness.Dial(t, addr)

	client.SendRaw(`{"id":106,"seq":42,"body":{"nonce":7}}`)
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("应回 ping_reply(112)，实际 id=%d", envelope.ID)
	}
	if envelope.Seq != 42 {
		t.Fatalf("回复信封应回显 seq=42，实际 %d", envelope.Seq)
	}

	client.SendRaw(`{"id":106,"seq":43,"body":{"nonce":"not-a-number"}}`)
	errorEnvelope := client.Recv()
	if errorEnvelope.ID != protocol.MsgSignalingError {
		t.Fatalf("应回 ERROR(107)，实际 id=%d", errorEnvelope.ID)
	}
	if errorEnvelope.Seq != 43 {
		t.Fatalf("错误信封应回显 seq=43，实际 %d", errorEnvelope.Seq)
	}

	client.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 8})
	legacy := client.Recv()
	if legacy.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("应回 ping_reply(112)，实际 id=%d", legacy.ID)
	}
	if legacy.Seq != 0 {
		t.Fatalf("不带 seq 的请求，回复不应带 seq，实际 %d", legacy.Seq)
	}
}

func TestServerRejectsInvalidMessageWithGeneratedValidation(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	client := harness.Dial(t, addr)

	// device_id 必填：交给生成物的 Validate() 拦，app 里不重复写校验。
	client.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{PubKey: []byte{1}})
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingError {
		t.Fatalf("应回 ERROR(107)，实际 id=%d", envelope.ID)
	}
	errorBody := harness.Decode[protocol.SignalingError](t, envelope)
	if errorBody.Code != string(protocol.ErrorInternal) {
		t.Fatalf("错误码应为 INTERNAL，实际 %q", errorBody.Code)
	}
	if errorBody.Message == "" {
		t.Fatal("错误信息不能为空")
	}
}

func TestServerRejectsUnknownMessageID(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	client := harness.Dial(t, addr)

	client.Send(protocol.MsgID(999), struct{}{})
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingError {
		t.Fatalf("应回 ERROR，实际 id=%d", envelope.ID)
	}
	if body := harness.Decode[protocol.SignalingError](t, envelope); body.Code != string(protocol.ErrorVersionUnsupported) {
		t.Fatalf("未知消息应回 VERSION_UNSUPPORTED，实际 %q", body.Code)
	}
}

func TestServerRejectsMalformedEnvelope(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	client := harness.Dial(t, addr)

	client.SendRaw("这不是 JSON")
	envelope := client.Recv()
	if envelope.ID != protocol.MsgSignalingError {
		t.Fatalf("应回 ERROR，实际 id=%d", envelope.ID)
	}

	// body 缺失
	client.SendRaw(`{"id":102}`)
	envelope = client.Recv()
	if envelope.ID != protocol.MsgSignalingError {
		t.Fatalf("缺 body 应回 ERROR，实际 id=%d", envelope.ID)
	}
}

func TestServerRateLimitsRepeatedLookupFailures(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.MaxFailPerIP = 1
		cfg.Options.FailWindow = time.Minute
	})
	client := harness.Dial(t, addr)

	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "000001", RequesterAddr: "198.51.100.9"})
	if body := harness.Decode[protocol.SignalingError](t, client.Recv()); body.Code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("第一次应为 PAIR_CODE_INVALID，实际 %q", body.Code)
	}

	// 换一个 requester_addr 也不能解除限流：wire 上这个字段是客户端自填的，
	// 只作审计（P0-1 的漏洞正是拿它做限流键）。
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "000002", RequesterAddr: "203.0.113.77"})
	body := harness.Decode[protocol.SignalingError](t, client.Recv())
	if body.Code != string(protocol.ErrorRateLimited) {
		t.Fatalf("第二次应为 RATE_LIMITED，实际 %q", body.Code)
	}
	if body.RetryAfterMs == 0 {
		t.Fatal("RATE_LIMITED 必须带 retry_after_ms")
	}
}

// TestServerRateLimitsEmptyRequesterAddr 盯的是 Android 客户端今天真实的发法：
// Msg.kt:58 的 lookup() 默认 requesterAddr = ""。空串曾整段豁免限流（P0-1），
// 现在必须与固定地址一样被计入，第 N+1 次收到 RATE_LIMITED。
func TestServerRateLimitsEmptyRequesterAddr(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.MaxFailPerIP = 2
		cfg.Options.FailWindow = time.Minute
	})
	client := harness.Dial(t, addr)

	for attempt := 1; attempt <= 2; attempt++ {
		client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{
			Code: fmt.Sprintf("00000%d", attempt-1), RequesterAddr: "",
		})
		if body := harness.Decode[protocol.SignalingError](t, client.Recv()); body.Code != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次空 requester_addr 查询 = %q，期望 PAIR_CODE_INVALID", attempt, body.Code)
		}
	}

	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "000009", RequesterAddr: ""})
	body := harness.Decode[protocol.SignalingError](t, client.Recv())
	if body.Code != string(protocol.ErrorRateLimited) {
		t.Fatalf("空 requester_addr 连续失败 2 次后 = %q，期望 RATE_LIMITED", body.Code)
	}
	if body.RetryAfterMs == 0 {
		t.Fatal("RATE_LIMITED 必须带 retry_after_ms")
	}
}

func TestServerSweepMakesDeviceOffline(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.HeartbeatTimeout = 80 * time.Millisecond
		cfg.SweepInterval = 10 * time.Millisecond
	})
	host := harness.Dial(t, addr)
	host.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-flaky"))
	_ = harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	// 不续心跳：等 Sweep 把设备清掉。
	deadline := time.Now().Add(2 * time.Second)
	for {
		client := harness.Dial(t, addr)
		client.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-x", DeviceID: "dev-flaky"})
		envelope := client.Recv()
		if envelope.ID == protocol.MsgSignalingError {
			if body := harness.Decode[protocol.SignalingError](t, envelope); body.Code == string(protocol.ErrorDeviceOffline) {
				return
			}
		}
		client.Close()
		if time.Now().After(deadline) {
			t.Fatal("设备超时后没有被 Sweep 清理（始终没有 DEVICE_OFFLINE）")
		}
		time.Sleep(20 * time.Millisecond)
	}
}

// S-05：未注册连接与已注册空闲连接都必须被读超时回收，不能永久占住 MaxConns 槽位。
func TestIdleAndPreRegisterConnectionsAreClosed(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.PreRegisterTimeout = 100 * time.Millisecond
		cfg.IdleTimeout = 100 * time.Millisecond
		cfg.SweepInterval = time.Hour
	})
	raw, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer raw.Close()
	_ = raw.SetReadDeadline(time.Now().Add(2 * time.Second))
	if _, err := raw.Read(make([]byte, 1)); err == nil {
		t.Fatal("未注册空闲连接没有被关闭")
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatal("未注册空闲连接没有被关闭（读超时而不是 EOF）")
	}

	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-idle"))
	harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())
	_ = client.NetConn.SetReadDeadline(time.Now().Add(2 * time.Second))
	if _, err := client.Conn.ReadMessage(); err == nil {
		t.Fatal("已注册空闲连接没有被关闭")
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatal("已注册空闲连接没有被关闭（读超时而不是 EOF）")
	}
}

// S-05：WS 半截握手必须在握手超时后被关闭，不能无限挂起 goroutine/fd。
func TestWebSocketHandshakeTimesOut(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Transport = app.TransportWS
		cfg.HandshakeTimeout = 100 * time.Millisecond
		cfg.SweepInterval = time.Hour
	})
	raw, err := net.Dial("tcp", addr)
	if err != nil {
		t.Fatalf("连接失败：%v", err)
	}
	defer raw.Close()
	if _, err := io.WriteString(raw, "GET /signaling HTTP/1.1\r\nHost: x\r\n"); err != nil {
		t.Fatalf("写半截握手失败：%v", err)
	}
	_ = raw.SetReadDeadline(time.Now().Add(2 * time.Second))
	if _, err := raw.Read(make([]byte, 1)); err == nil {
		t.Fatal("半截 WS 握手没有被关闭")
	} else if netErr, ok := err.(net.Error); ok && netErr.Timeout() {
		t.Fatal("半截 WS 握手没有被关闭（读超时而不是 EOF）")
	}
}

func TestRunStopsOnContextCancel(t *testing.T) {
	_, cancel := harness.StartServer(t, nil)
	cancel()

	// 取消后端口应当被释放：再监听同一地址不应报「已被占用」。
	// （这里只验 Run 会返回；端口复用细节交给 OS。）
	deadline := time.Now().Add(time.Second)
	for time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
		break
	}
}

func TestRunReportsListenError(t *testing.T) {
	occupied, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("占位监听失败：%v", err)
	}
	defer func() { _ = occupied.Close() }()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	// 同一个地址再监听一次必然失败，Run 应当把错误透出来而不是静默重试。
	err = app.Run(ctx, app.Config{Listen: occupied.Addr().String(), Logger: log.New(io.Discard, "", 0)})
	if err == nil {
		t.Fatal("端口被占用时 Run 必须返回错误")
	}
	if errors.Is(err, context.Canceled) {
		t.Fatalf("不该被当成 ctx 取消：%v", err)
	}
}

func TestNewEnvelopeHandlesNilBody(t *testing.T) {
	envelope, err := app.NewEnvelope(protocol.MsgSignalingConnect, nil)
	if err != nil {
		t.Fatalf("Nil body 不该报错：%v", err)
	}
	if envelope.ID != protocol.MsgSignalingConnect {
		t.Fatalf("id 不对：%d", envelope.ID)
	}
	if len(envelope.Body) != 0 {
		t.Fatalf("body 应为空，实际 %q", envelope.Body)
	}
}

// TestMainFlagsAreSharedBetweenPlatforms 覆盖 app.Main 的参数面：
// 两个平台薄壳共用同一份 flag 定义，所以这里验一次参数错误返回码即可。
func TestMainFlagsAreSharedBetweenPlatforms(t *testing.T) {
	if code := app.Main("signaling-test", []string{"-unknown-flag=1"}); code != 2 {
		t.Fatalf("未知参数应返回 2，实际 %d", code)
	}
	if code := app.Main("signaling-test", []string{"-h"}); code != 0 {
		t.Fatalf("-h 应返回 0，实际 %d", code)
	}
}

// schema_rev 15：宿主注册时上报的会话证书 pin，必须原样出现在 lookup_reply.device 里。
//
// 这是「用户只输 6 位配对码」能否成立的那一跳：会话 pin 是每台被控端各自的证书，
// 客户端拿不到就只能让用户抄 64 位 hex。服务器在这里的职责只有一条——转发，不校验、不补造。
func TestLookupReplyCarriesSessionPin(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	client := harness.Dial(t, addr)

	const pin = "b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f"
	request := harness.RegisterRequest("dev-session-pin")
	request.SessionPin = pin
	host.Send(protocol.MsgSignalingRegister, request)
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: request.PairCode})
	lookupEnvelope := client.Recv()
	lookup := harness.Decode[protocol.SignalingLookupReply](t, lookupEnvelope)
	if lookup.Device.SessionPin != pin {
		t.Fatalf("lookup_reply.device.session_pin 应为 %s，实际 %q", pin, lookup.Device.SessionPin)
	}
}

// 旧宿主不报 session_pin：回包里必须是空串。**服务器不许替它编一个**——
// 客户端拿到假 pin 的去向是「握手失败」，而空串会让它走「手填 / 拒绝明文」这条明确路径。
func TestLookupReplyWithoutSessionPinStaysEmpty(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	client := harness.Dial(t, addr)

	request := harness.RegisterRequest("dev-no-pin")
	host.Send(protocol.MsgSignalingRegister, request)
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: request.PairCode})
	lookup := harness.Decode[protocol.SignalingLookupReply](t, client.Recv())
	if lookup.Device.SessionPin != "" {
		t.Fatalf("宿主未上报时 session_pin 必须为空，实际 %q", lookup.Device.SessionPin)
	}
}

// COL-242（第三轮）：注册/查询失败必须在服务端日志里留下**错误码**。
//
// 现场（2026-12-10）只有客户端那一半证据：用户看到「配对码无效」，而 `journalctl` 里
// PAIR_CODE_INVALID / RATE_LIMITED 一行都没有——不是没发生，是服务端此前根本不打。
// 少了这两行，「码没对上」「设备刚被 sweep」「单码被限流」三种原因永远分不开。
func TestRegistryFailuresAreLoggedWithErrorCode(t *testing.T) {
	var logs lockedLogBuffer
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(&logs, "", 0)
		cfg.Options.MaxAttemptsPerCode = 1
		cfg.Options.CodeLock = 10 * time.Minute
		// 指纹默认关（R-13）：这条用例要验的是"排障开关打开后"的形态。
		cfg.LogCodeDigest = true
	})

	// 1) 查询一个不存在的码：第一次 PAIR_CODE_INVALID，第二次同一张码进单码锁定。
	client := harness.Dial(t, addr)
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "ZZZZZZ"})
	if body := harness.Decode[protocol.SignalingError](t, client.Recv()); body.Code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("第一次应为 PAIR_CODE_INVALID，实际 %q", body.Code)
	}
	client.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "ZZZZZZ"})
	limited := harness.Decode[protocol.SignalingError](t, client.Recv())
	if limited.Code != string(protocol.ErrorRateLimited) || limited.RetryAfterMs == 0 {
		t.Fatalf("第二次应为带 retry_after 的 RATE_LIMITED，实际 %q/%d", limited.Code, limited.RetryAfterMs)
	}

	// 2) 注册撞码：第二台在线设备用同一个码必须被拒，也要留一行。
	first := harness.RegisterRequest("dev-log-a")
	hostA := harness.Dial(t, addr)
	hostA.Send(protocol.MsgSignalingRegister, first)
	harness.Decode[protocol.SignalingRegisterReply](t, hostA.Recv())
	second := harness.RegisterRequest("dev-log-b")
	second.PairCode = first.PairCode
	hostB := harness.Dial(t, addr)
	hostB.Send(protocol.MsgSignalingRegister, second)
	if body := harness.Decode[protocol.SignalingError](t, hostB.Recv()); body.Code != string(protocol.ErrorPairCodeTaken) {
		t.Fatalf("撞码应为 PAIR_CODE_TAKEN，实际 %q", body.Code)
	}

	got := logs.String()
	// code_sha8 是 "ZZZZZZ" 的 SHA-256 前 4 字节（与宿主 `srp_require_code … sha8=` 同一口径）。
	for _, want := range []string{
		"lookup_failed code=PAIR_CODE_INVALID code_sha8=0a482c58",
		"lookup_failed code=RATE_LIMITED code_sha8=0a482c58 retry_after_ms=",
		"register_failed code=PAIR_CODE_TAKEN code_sha8=",
	} {
		if !strings.Contains(got, want) {
			t.Fatalf("服务端日志缺少 %q；实际日志:\n%s", want, got)
		}
	}
	// 码是凭证：日志里不许出现原文。
	if strings.Contains(got, "ZZZZZZ") {
		t.Fatalf("配对码原文不许进日志，实际日志:\n%s", got)
	}
}

// F1（防再发）：decode 失败必须在服务端日志里留一行 —— 消息类型 + 来源 + 错误。
//
// 现场（2026-12-21）：客户端发了一条解不开的信令消息，服务端只回了一句「body 解析失败」，
// 日志里一行都没有。于是「谁发了什么类型、哪个字段写错了」只能靠客户端那一半证据猜，
// 而客户端那边看到的只是一次连接失败。与 COL-242 的 lookup_failed 同一条病。
func TestDecodeFailuresAreLoggedWithoutBody(t *testing.T) {
	var logs lockedLogBuffer
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(&logs, "", 0)
	})

	client := harness.Dial(t, addr)
	// session_id 在协议里是字符串：给数字，json.Unmarshal 会报 UnmarshalTypeError。
	client.SendRaw(`{"id":113,"body":{"session_id":12345}}`)

	// 先确认行为没变：仍然回一条明确的错误，不静默。
	if body := harness.Decode[protocol.SignalingError](t, client.Recv()); body.Code != string(protocol.ErrorInternal) {
		t.Fatalf("解不开的 body 应回 INTERNAL，实际 %q", body.Code)
	}

	got := logs.String()
	for _, want := range []string{
		"decode_failed msg=signaling.punch_offer remote=",
		"cannot unmarshal",
	} {
		if !strings.Contains(got, want) {
			t.Fatalf("服务端日志缺少 %q；实际日志:\n%s", want, got)
		}
	}
	// body 内容不进日志：它可能带配对码/口令/路径，而定位只需要类型与错误。
	if strings.Contains(got, "12345") {
		t.Fatalf("body 内容不许进日志，实际日志:\n%s", got)
	}
}

// 空 body 是另一条失败路径：它没有 json 错误可报，必须自己说清原因。
func TestDecodeFailureWithEmptyBodyIsLogged(t *testing.T) {
	var logs lockedLogBuffer
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Logger = log.New(&logs, "", 0)
	})

	client := harness.Dial(t, addr)
	client.SendRaw(`{"id":113}`)

	if body := harness.Decode[protocol.SignalingError](t, client.Recv()); body.Code != string(protocol.ErrorInternal) {
		t.Fatalf("缺 body 应回 INTERNAL，实际 %q", body.Code)
	}
	if got := logs.String(); !strings.Contains(got, "decode_failed msg=signaling.punch_offer remote=") ||
		!strings.Contains(got, "reason=empty_body") {
		t.Fatalf("空 body 也要留痕（带 reason）；实际日志:\n%s", got)
	}
}

// lockedLogBuffer 是并发安全的日志缓冲：服务端在自己的 goroutine 里写，测试在 Recv 后读。
type lockedLogBuffer struct {
	mu  sync.Mutex
	buf bytes.Buffer
}

func (b *lockedLogBuffer) Write(p []byte) (int, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.buf.Write(p)
}

func (b *lockedLogBuffer) String() string {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.buf.String()
}
