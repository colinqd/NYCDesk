package app_test

// w16_test.go：W1.6「信令补齐」的 app 级证据（真 socket / 真 Run 循环）。
//
// 覆盖任务卡的 5 条必测在传输层的行为：
//   1) 候选转推到达对端，且不回给发送方；
//   2) relay(105) 分支可达（schema_rev 8 起方向是 both：入站申请 → 服务器填满后推送）；
//   3) 请求方公钥不符被拒（AUTH_FAILED）；不带公钥的老客户端放行；
//   4) Run 关闭时等待在飞连接，无残留 goroutine；
//   5) --log-level / --hook-addr 不是装饰。

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"log"
	"net"
	"net/http"
	"runtime"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/test/harness"
)

// connectWithPubKey 曾经是 server.go 线上解码视图的测试副本；schema_rev 8 把 pub_key
// 收编进 [signaling.connect] 以后，那条入站路径与生成结构体完全一致，副本随之删除。
// 现在带公钥的请求就是 protocol.SignalingConnect{PubKey: ...}。

func TestCandidateForwardReachesPeerWithoutEcho(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	viewer := harness.Dial(t, addr)

	register := harness.RegisterRequest("dev-host")
	host.Send(protocol.MsgSignalingRegister, register)
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: register.PairCode})
	harness.Decode[protocol.SignalingLookupReply](t, viewer.Recv())
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-fwd", DeviceID: "dev-host"})
	harness.Decode[protocol.SignalingConnectReply](t, viewer.Recv())

	viewer.Send(protocol.MsgSignalingCandidate, protocol.SignalingCandidate{
		SessionID: "sess-fwd", Addr: "10.9.9.9", Port: 4040, Proto: "udp", Kind: "srflx", Priority: 1,
	})
	if reply := viewer.Recv(); reply.ID != protocol.MsgSignalingCandidateReply {
		t.Fatalf("发送方应收到 candidate_reply，实际 id=%d", reply.ID)
	}

	pushed := host.Recv()
	if pushed.ID != protocol.MsgSignalingCandidate {
		t.Fatalf("对端应收到转推候选(%d)，实际 id=%d", protocol.MsgSignalingCandidate, pushed.ID)
	}
	body := harness.Decode[protocol.SignalingCandidate](t, pushed)
	if body.SessionID != "sess-fwd" || body.Addr != "10.9.9.9" || body.Port != 4040 {
		t.Fatalf("转推字段不对：%+v", body)
	}

	// 发送方的下一条消息必须是 ping_reply —— 若候选被回声，这里会先收到 104。
	viewer.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 7})
	if next := viewer.Recv(); next.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("发送方收到自己的候选回声：id=%d", next.ID)
	}
}

// schema_rev 8：relay 方向 both。入站请求只带 session_id（生成结构体的零值之外无必填字段），
// 出站授权由服务器把 addr/port/token/expires_at_ms 填满后推给会话内两端。
// 断言「四个字段都非空」就是「方向声明真的落地」的证据：字段仍 required 时这条请求会被
// Validate() 拒掉，服务端只能再写一套手工校验。
func TestRelayBranchIsReachable(t *testing.T) {
	// 中继配置走与生产同一条路径（registry.Options.Relay）：没有它 RelayTo 会拒，
	// 这里断言的是「真下发了能用的授权」，不是「分支可达」。
	relaySecret := bytes.Repeat([]byte{0x5E}, 32)
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.Relay = registry.RelayOptions{
			Addr: "relay.nycdesk.test", Port: 3002, Secret: relaySecret, TTL: 60 * time.Second,
		}
	})
	host := harness.Dial(t, addr)
	viewer := harness.Dial(t, addr)

	register := harness.RegisterRequest("dev-host")
	host.Send(protocol.MsgSignalingRegister, register)
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: register.PairCode})
	harness.Decode[protocol.SignalingLookupReply](t, viewer.Recv())
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-relay", DeviceID: "dev-host"})
	harness.Decode[protocol.SignalingConnectReply](t, viewer.Recv())

	viewer.Send(protocol.MsgSignalingRelay, protocol.SignalingRelay{SessionID: "sess-relay"})
	relayEnvelope := viewer.Recv()
	if relayEnvelope.ID != protocol.MsgSignalingRelay {
		t.Fatalf("relay 请求应回 %d，实际 %d", protocol.MsgSignalingRelay, relayEnvelope.ID)
	}
	grant := harness.Decode[protocol.SignalingRelay](t, relayEnvelope)
	if grant.Token == "" || grant.Addr == "" || grant.SessionID != "sess-relay" {
		t.Fatalf("授权不完整：%+v", grant)
	}
	if grant.ExpiresAtMs == 0 {
		t.Fatalf("授权缺 expires_at_ms：%+v", grant)
	}
	// 地址/端口现在来自配置（W2.3 之前是占位 <device>.relay.nycdesk:0）。
	if grant.Addr != "relay.nycdesk.test" || grant.Port != 3002 {
		t.Fatalf("授权地址应取自配置，实际 %s:%d", grant.Addr, grant.Port)
	}
	// 出站授权必须在 wire 上带全四个键，不能因为客户端申请里没填就整键消失。
	var rawBody map[string]json.RawMessage
	if err := json.Unmarshal(relayEnvelope.Body, &rawBody); err != nil {
		t.Fatalf("relay 授权不是 JSON 对象：%v", err)
	}
	for _, key := range []string{"addr", "port", "token", "expires_at_ms"} {
		if _, present := rawBody[key]; !present {
			t.Fatalf("relay 授权缺字段 %q：%s", key, relayEnvelope.Body)
		}
	}
	peerEnvelope := host.Recv()
	if peerEnvelope.ID != protocol.MsgSignalingRelay {
		t.Fatalf("对端也应收到 relay 授权，实际 id=%d", peerEnvelope.ID)
	}
	// 两端必须是不同的票（一次性票据共用的后果是只有一端能进）。
	peerGrant := harness.Decode[protocol.SignalingRelay](t, peerEnvelope)
	if peerGrant.Token == grant.Token {
		t.Fatal("两端拿到同一张中继票：一次性票据无法被两方各用一次")
	}

	// schema_rev 28：票发下去的同时，两端各收一条中继腿的 peer_state（offering）——
	// 「对端已经拿着票在去中继的路上」正是宿主据此把 7 秒盲等换成事件驱动的依据。
	// 它排在授权之后，所以必须在这里显式消费掉，否则下面那条"下一条消息是错误"会被它顶掉。
	stateEnvelope := viewer.Recv()
	if stateEnvelope.ID != protocol.MsgSignalingPeerState {
		t.Fatalf("授权之后应收到 peer_state(115)，实际 id=%d", stateEnvelope.ID)
	}
	state := harness.Decode[protocol.SignalingPeerState](t, stateEnvelope)
	if state.Leg != protocol.PeerLegRelay || state.State != protocol.PeerStateOffering ||
		state.SessionID != "sess-relay" {
		t.Fatalf("中继腿的 peer_state 不对：%+v", state)
	}

	// 缺 session_id 的申请必须走生成物的 Validate()，不是服务端手写分支。
	viewer.Send(protocol.MsgSignalingRelay, protocol.SignalingRelay{})
	if body := harness.Decode[protocol.SignalingError](t, viewer.Recv()); body.Code != string(protocol.ErrorInternal) {
		t.Fatalf("空 session_id 的 relay 应被拒，实际 %q", body.Code)
	}
}

func TestConnectPubKeyMismatchIsRejected(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	viewer := harness.Dial(t, addr)

	host.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-host"))
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	// 观众先注册自己的公钥，形成 TOFU 绑定。
	pubKey := []byte{0x11, 0x22, 0x33}
	viewer.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{
		DeviceID: "dev-viewer", PubKey: pubKey, PairCode: harness.PairCodeFor("dev-viewer"),
	})
	harness.Decode[protocol.SignalingRegisterReply](t, viewer.Recv())

	// 不符 → IDENTITY_CHANGED（schema_rev 9 的独立错误码，客户端据此引导重新配对）。
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{
		SessionID: "sess-bad", DeviceID: "dev-host", PubKey: []byte{0x99},
	})
	errBody := harness.Decode[protocol.SignalingError](t, viewer.Recv())
	if errBody.Code != string(protocol.ErrorIdentityChanged) {
		t.Fatalf("公钥不符应 IDENTITY_CHANGED，实际 %q（%s）", errBody.Code, errBody.Message)
	}

	// 一致 → connect_reply。
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{
		SessionID: "sess-ok", DeviceID: "dev-host", PubKey: pubKey,
	})
	if reply := viewer.Recv(); reply.ID != protocol.MsgSignalingConnectReply {
		t.Fatalf("公钥一致应成功，实际 id=%d", reply.ID)
	}

	// 未注册连接声明公钥 → AUTH_FAILED（不静默接受）。
	anon := harness.Dial(t, addr)
	anon.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{
		SessionID: "sess-anon", DeviceID: "dev-host", PubKey: []byte{0x01},
	})
	if body := harness.Decode[protocol.SignalingError](t, anon.Recv()); body.Code != string(protocol.ErrorAuthFailed) {
		t.Fatalf("未注册请求方带公钥应 AUTH_FAILED，实际 %q", body.Code)
	}
}

// schema_rev 8：不带 pub_key 的老主控端必须原样能连 —— 服务端不做 TOFU 绑定，
// 既不拒绝也不伪造身份。这条用例刻意发**原始 JSON**（一个字都不认识 pub_key 的报文），
// 而不是构造生成结构体的零值：前者才是老客户端的真实线格式。
func TestConnectWithoutPubKeyKeepsLegacyPath(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.Relay = registry.RelayOptions{
			Addr: "relay.nycdesk.test", Port: 3002,
			Secret: bytes.Repeat([]byte{0x5E}, 32), TTL: time.Minute,
		}
	})
	host := harness.Dial(t, addr)
	legacy := harness.Dial(t, addr)

	host.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-host"))
	harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	legacy.SendRaw(`{"id":103,"body":{"session_id":"sess-legacy","device_id":"dev-host"}}`)
	envelope := legacy.Recv()
	if envelope.ID != protocol.MsgSignalingConnectReply {
		t.Fatalf("老客户端应收到 connect_reply(%d)，实际 id=%d（%s）",
			protocol.MsgSignalingConnectReply, envelope.ID, envelope.Body)
	}
	// 键集合必须严格等于 schema：回包里不会因为来了 pub_key 就多出字段。
	harness.AssertWireKeys(t, envelope, &protocol.SignalingConnectReply{})

	// 回包后会话确实建立了：中继申请能解析到这个 session。
	legacy.Send(protocol.MsgSignalingRelay, protocol.SignalingRelay{SessionID: "sess-legacy"})
	if grant := legacy.Recv(); grant.ID != protocol.MsgSignalingRelay {
		t.Fatalf("老客户端建立的会话应可申请中继，实际 id=%d", grant.ID)
	}
}

func TestRunWaitsForInflightConnections(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	ready := make(chan net.Addr, 1)
	done := make(chan error, 1)
	go func() {
		done <- app.Run(ctx, app.Config{
			Listen:        "127.0.0.1:0",
			SweepInterval: 20 * time.Millisecond,
			Logger:        log.New(io.Discard, "", 0),
			Ready:         func(addr net.Addr) { ready <- addr },
		})
	}()

	var addr net.Addr
	select {
	case addr = <-ready:
	case <-time.After(3 * time.Second):
		t.Fatal("服务端未在 3s 内就绪")
	}

	client := harness.Dial(t, addr.String())
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-leak"))
	harness.Decode[protocol.SignalingRegisterReply](t, client.Recv())

	before := runtime.NumGoroutine()
	cancel()
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("Run 返回错误：%v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("ctx 取消后 Run 未返回：在飞连接未被关闭/等待")
	}

	// Run 已返回 == 所有 per-connection goroutine 已退出。给调度器一点时间收敛。
	deadline := time.Now().Add(2 * time.Second)
	for runtime.NumGoroutine() > before && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	if after := runtime.NumGoroutine(); after > before {
		t.Fatalf("Run 返回后 goroutine 未收敛：before=%d after=%d", before, after)
	}
}

func TestLogLevelFiltersInfoOutput(t *testing.T) {
	var infoBuf, errorBuf bytes.Buffer

	infoAddr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.LogLevel = "info"
		cfg.Logger = log.New(&infoBuf, "", 0)
	})
	infoClient := harness.Dial(t, infoAddr)
	infoClient.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-info"))
	harness.Decode[protocol.SignalingRegisterReply](t, infoClient.Recv())
	if !strings.Contains(infoBuf.String(), "register device=dev-info") {
		t.Fatalf("info 级别应输出注册日志，实际 %q", infoBuf.String())
	}

	errorAddr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.LogLevel = "error"
		cfg.Logger = log.New(&errorBuf, "", 0)
	})
	errorClient := harness.Dial(t, errorAddr)
	errorClient.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-error"))
	harness.Decode[protocol.SignalingRegisterReply](t, errorClient.Recv())
	if errorBuf.Len() != 0 {
		t.Fatalf("error 级别不应输出 info 日志，实际 %q", errorBuf.String())
	}
}

func TestHookAddrServesHealthz(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	ready := make(chan net.Addr, 1)
	hookReady := make(chan net.Addr, 1)
	done := make(chan error, 1)
	go func() {
		done <- app.Run(ctx, app.Config{
			Listen:    "127.0.0.1:0",
			HookAddr:  "127.0.0.1:0",
			Logger:    log.New(io.Discard, "", 0),
			Ready:     func(addr net.Addr) { ready <- addr },
			HookReady: func(addr net.Addr) { hookReady <- addr },
		})
	}()

	var hookAddr net.Addr
	select {
	case <-ready:
	case <-time.After(3 * time.Second):
		t.Fatal("服务端未在 3s 内就绪")
	}
	select {
	case hookAddr = <-hookReady:
	case <-time.After(3 * time.Second):
		t.Fatal("hook 未在 3s 内就绪")
	}

	resp, err := http.Get("http://" + hookAddr.String() + "/healthz")
	if err != nil {
		t.Fatalf("GET /healthz 失败：%v", err)
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("/healthz 状态码 = %d，期望 200", resp.StatusCode)
	}
	var payload struct {
		Status   string `json:"status"`
		Devices  int    `json:"devices"`
		Sessions int    `json:"sessions"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&payload); err != nil {
		t.Fatalf("/healthz 不是合法 JSON：%v", err)
	}
	if payload.Status != "ok" {
		t.Fatalf("/healthz.status = %q，期望 ok", payload.Status)
	}

	cancel()
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("Run 返回错误：%v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("ctx 取消后 Run 未返回")
	}
}
