package app_test

// w16_test.go：W1.6「信令补齐」的 app 级证据（真 socket / 真 Run 循环）。
//
// 覆盖任务卡的 5 条必测在传输层的行为：
//   1) 候选转推到达对端，且不回给发送方；
//   2) relay(105) 分支可达；
//   3) 请求方公钥不符被拒（AUTH_FAILED）；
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
	"nycdesk/signaling/test/harness"
)

// connectWithPubKey 与 server.go 的线上解码视图对齐：多一个可选 pub_key。
type connectWithPubKey struct {
	protocol.SignalingConnect
	PubKey []byte `json:"pub_key,omitempty"`
}

func TestCandidateForwardReachesPeerWithoutEcho(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	viewer := harness.Dial(t, addr)

	host.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-host"))
	registered := harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())

	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: registered.PairCode})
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

func TestRelayBranchIsReachable(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	host := harness.Dial(t, addr)
	viewer := harness.Dial(t, addr)

	host.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("dev-host"))
	registered := harness.Decode[protocol.SignalingRegisterReply](t, host.Recv())
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: registered.PairCode})
	harness.Decode[protocol.SignalingLookupReply](t, viewer.Recv())
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-relay", DeviceID: "dev-host"})
	harness.Decode[protocol.SignalingConnectReply](t, viewer.Recv())

	viewer.Send(protocol.MsgSignalingRelay, map[string]string{"session_id": "sess-relay"})
	relayEnvelope := viewer.Recv()
	if relayEnvelope.ID != protocol.MsgSignalingRelay {
		t.Fatalf("relay 请求应回 %d，实际 %d", protocol.MsgSignalingRelay, relayEnvelope.ID)
	}
	grant := harness.Decode[protocol.SignalingRelay](t, relayEnvelope)
	if grant.Token == "" || grant.Addr == "" || grant.SessionID != "sess-relay" {
		t.Fatalf("授权不完整：%+v", grant)
	}
	if peer := host.Recv(); peer.ID != protocol.MsgSignalingRelay {
		t.Fatalf("对端也应收到 relay 授权，实际 id=%d", peer.ID)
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
	viewer.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{DeviceID: "dev-viewer", PubKey: pubKey})
	harness.Decode[protocol.SignalingRegisterReply](t, viewer.Recv())

	// 不符 → AUTH_FAILED。
	viewer.Send(protocol.MsgSignalingConnect, connectWithPubKey{
		SignalingConnect: protocol.SignalingConnect{SessionID: "sess-bad", DeviceID: "dev-host"},
		PubKey:           []byte{0x99},
	})
	errBody := harness.Decode[protocol.SignalingError](t, viewer.Recv())
	if errBody.Code != string(protocol.ErrorAuthFailed) {
		t.Fatalf("公钥不符应 AUTH_FAILED，实际 %q（%s）", errBody.Code, errBody.Message)
	}

	// 一致 → connect_reply。
	viewer.Send(protocol.MsgSignalingConnect, connectWithPubKey{
		SignalingConnect: protocol.SignalingConnect{SessionID: "sess-ok", DeviceID: "dev-host"},
		PubKey:           pubKey,
	})
	if reply := viewer.Recv(); reply.ID != protocol.MsgSignalingConnectReply {
		t.Fatalf("公钥一致应成功，实际 id=%d", reply.ID)
	}

	// 未注册连接声明公钥 → AUTH_FAILED（不静默接受）。
	anon := harness.Dial(t, addr)
	anon.Send(protocol.MsgSignalingConnect, connectWithPubKey{
		SignalingConnect: protocol.SignalingConnect{SessionID: "sess-anon", DeviceID: "dev-host"},
		PubKey:           []byte{0x01},
	})
	if body := harness.Decode[protocol.SignalingError](t, anon.Recv()); body.Code != string(protocol.ErrorAuthFailed) {
		t.Fatalf("未注册请求方带公钥应 AUTH_FAILED，实际 %q", body.Code)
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
