// Package e2e 是信令的双进程级联调（同进程内起真 server + 两个真 TCP client）。
//
// 为什么它必须存在：registry / wire 的单测都是「函数级」的，只有这里能证明
// 「注册 → 配对码 → 查询 → 连接 → 候选 → 心跳 → 超时清理」这条**主链路**真的能跑通。
//
// 两种承载跑同一条链路（QA F4）：
//   - ndjson：本机脚本 / 冒烟测试用的承载；
//   - ws：真实部署的承载（自实现 RFC6455，握手 + 掩码帧 + 二进制消息）。
//
// 主链路只有一份实现（runMainPath），两个 Test 只是换 dialer —— 否则两条链路的断言
// 迟早会漂移，而且复制门禁会把两份几乎相同的用例判成重复块（这是对的）。
//
// 回包键集合断言（QA F1）：每条 reply 都要过 harness.AssertWireKeys，
// 它保证「wire 上的键 == schema 字段名」，没有 PascalCase、没有 last_seen/addr。
//
// 夹具（起服务 / 连上去 / 收发 / 解析）在 test/harness 里，与 internal/app 的集成测试共用
// 同一份实现：两处各写一份会被复制门禁判为重复块，而且夹具漂移会让两层测试结论不一致。
package e2e

import (
	"bytes"
	"errors"
	"io"
	"net"
	"testing"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/registry"
	"nycdesk/signaling/internal/relaytoken"
	"nycdesk/signaling/test/harness"
)

// transport 一种承载的接入方式：起服务器时要改的 Config + 连上来时用的 dialer。
type transport struct {
	name   string
	mutate func(*app.Config)
	dial   func(*testing.T, string) *harness.Client
}

// relayTestSecret / withTestRelay：主链路里那一步「申请中继」要求服务器**真的**配了中继
// （W2.3 起未配置会回 RELAY_REQUIRED，而不是发一张占位票）。测试值与生产走同一套校验。
var relayTestSecret = bytes.Repeat([]byte{0x3D}, relaytoken.MinSecretBytes)

const (
	testRelayAddr = "relay.nycdesk.test"
	testRelayPort = 3002
)

func withTestRelay(cfg *app.Config) {
	cfg.Options.Relay = registry.RelayOptions{
		Addr:   testRelayAddr,
		Port:   testRelayPort,
		Secret: relayTestSecret,
		TTL:    time.Minute,
	}
}

var transports = []transport{
	{name: "ndjson", mutate: withTestRelay, dial: harness.Dial},
	{
		name: "ws",
		mutate: func(cfg *app.Config) {
			cfg.Transport = app.TransportWS
			withTestRelay(cfg)
		},
		dial: harness.DialWS,
	},
}

// TestSignalingMainPath 在两种承载上各跑一遍 P0 信令主链路。
func TestSignalingMainPath(t *testing.T) {
	for _, tr := range transports {
		tr := tr
		t.Run(tr.name, func(t *testing.T) {
			runMainPath(t, tr)
		})
	}
}

// runMainPath 在**进程内**起的服务端上跑主链路（承载用 tr 决定）。
func runMainPath(t *testing.T, tr transport) {
	addr, _ := harness.StartServer(t, tr.mutate)
	driveMainPath(t, addr, tr)
}

// driveMainPath 主链路的唯一实现（register → lookup → connect → candidate → ping）。
//
// 抽成「给地址就开跑」是因为 F4 还要求同一条链路能跑在**真实二进制**上
// （见 subprocess_test.go）：如果给子进程再写一份流程，两份断言迟早漂移，
// 而复制门禁也一定会把两份几乎相同的用例判成重复块——这是对的。
func driveMainPath(t *testing.T, addr string, tr transport) {
	host := tr.dial(t, addr)
	viewer := tr.dial(t, addr)

	// 1) register：回包必须是 register_reply（108），不是借用请求 id。
	// 配对码由宿主自设（rev 19 起必填）：测试自己记着这个码，服务端不会回传它。
	const hostPairCode = "135791"
	host.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{
		DeviceID:     "e2e-host",
		PubKey:       []byte("pubkey"),
		Candidates:   []protocol.Candidate{{Addr: "192.168.0.2", Port: 24801, Proto: "udp", Kind: "host", Priority: 7}},
		Capabilities: []string{"h264", "h265"},
		Profile:      "cad",
		PairCode:     hostPairCode,
	})
	registeredEnvelope := host.Recv()
	if registeredEnvelope.ID != protocol.MsgSignalingRegisterReply {
		t.Fatalf("register 回包 id 应为 %d（register_reply），实际 %d",
			protocol.MsgSignalingRegisterReply, registeredEnvelope.ID)
	}
	body := harness.AssertWireKeys(t, registeredEnvelope, &protocol.SignalingRegisterReply{})
	registered := harness.Decode[protocol.SignalingRegisterReply](t, registeredEnvelope)
	if registered.DeviceID != "e2e-host" {
		t.Fatalf("register_reply.device_id 应回显请求值，实际 %q", registered.DeviceID)
	}
	// rev 19：回执里没有 pair_code（服务端不再下发码），expires_at_ms 恒为 0（码无到期）。
	if _, leaked := body["pair_code"]; leaked {
		t.Fatalf("register_reply 不得携带 pair_code：%v", body)
	}
	if registered.ExpiresAtMs != 0 {
		t.Fatalf("配对码无到期时间，expires_at_ms 应为 0，实际 %d", registered.ExpiresAtMs)
	}
	if _, leaked := body["addr"]; leaked {
		t.Fatal("register_reply 不允许携带 addr")
	}

	// 2) lookup：回包必须是 lookup_reply（109），device 用 DeviceInfo（无 addr/last_seen）。
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{
		Code: hostPairCode, RequesterAddr: "192.168.0.3",
	})
	lookupEnvelope := viewer.Recv()
	if lookupEnvelope.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("lookup 回包 id 应为 %d（lookup_reply），实际 %d",
			protocol.MsgSignalingLookupReply, lookupEnvelope.ID)
	}
	lookupBody := harness.AssertWireKeys(t, lookupEnvelope, &protocol.SignalingLookupReply{})
	deviceBody, ok := lookupBody["device"]
	if !ok {
		t.Fatalf("lookup_reply 必须带 device 对象，实际键 %v", lookupBody)
	}
	// device 是嵌套结构体：它自己的键集合也必须等于 DeviceInfo 的字段表。
	harness.AssertWireKeys(t, app.Envelope{Body: deviceBody}, &protocol.DeviceInfo{})

	found := harness.Decode[protocol.SignalingLookupReply](t, lookupEnvelope)
	if found.Device.DeviceID != "e2e-host" {
		t.Fatalf("查到的设备不对：%q", found.Device.DeviceID)
	}
	if found.Device.Profile != "cad" {
		t.Fatalf("profile 应随设备带回：%q", found.Device.Profile)
	}
	if len(found.Candidates) != 1 {
		t.Fatalf("应带回 1 个候选，实际 %d", len(found.Candidates))
	}
	t.Logf("lookup_ok device=%s candidates=%d", found.Device.DeviceID, len(found.Candidates))

	// 自设码长期有效：第二次查询必须照样成功（rev 19 删掉了一次性消费）。
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: hostPairCode})
	if second := viewer.Recv(); second.ID != protocol.MsgSignalingLookupReply {
		t.Fatalf("自设码第二次查询应仍是 lookup_reply，实际 id=%d", second.ID)
	}

	// 3) connect：回包是 connect_reply（110），带 session_id。
	viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "e2e-sess", DeviceID: "e2e-host"})
	connectEnvelope := viewer.Recv()
	if connectEnvelope.ID != protocol.MsgSignalingConnectReply {
		t.Fatalf("connect 回包 id 应为 %d（connect_reply），实际 %d",
			protocol.MsgSignalingConnectReply, connectEnvelope.ID)
	}
	harness.AssertWireKeys(t, connectEnvelope, &protocol.SignalingConnectReply{})
	if ack := harness.Decode[protocol.SignalingConnectReply](t, connectEnvelope); ack.SessionID != "e2e-sess" {
		t.Fatalf("connect_reply.session_id 应回显 e2e-sess，实际 %q", ack.SessionID)
	}

	// 4) candidate：回包是 candidate_reply（111）。
	viewer.Send(protocol.MsgSignalingCandidate, protocol.SignalingCandidate{
		SessionID: "e2e-sess", Addr: "192.168.0.3", Port: 50000, Proto: "udp", Kind: "host", Priority: 3,
	})
	candidateEnvelope := viewer.Recv()
	if candidateEnvelope.ID != protocol.MsgSignalingCandidateReply {
		t.Fatalf("candidate 回包 id 应为 %d（candidate_reply），实际 %d",
			protocol.MsgSignalingCandidateReply, candidateEnvelope.ID)
	}
	harness.AssertWireKeys(t, candidateEnvelope, &protocol.SignalingCandidateReply{})

	// 4b) 候选必须转推到同 session 的对端（W1.6）：被控端收到 104，字段一致。
	forwardedEnvelope := host.Recv()
	if forwardedEnvelope.ID != protocol.MsgSignalingCandidate {
		t.Fatalf("对端应收到转推候选(%d)，实际 %d", protocol.MsgSignalingCandidate, forwardedEnvelope.ID)
	}
	// 注意：候选的 wire 字段本来就含 addr，不能用 AssertWireKeys（它把 addr 视为
	// C++ 内部结构体直出的指纹）；用生成结构体逐字段断言。
	forwarded := harness.Decode[protocol.SignalingCandidate](t, forwardedEnvelope)
	if forwarded.SessionID != "e2e-sess" || forwarded.Addr != "192.168.0.3" || forwarded.Port != 50000 {
		t.Fatalf("转推候选字段不对：%+v", forwarded)
	}

	// 4c) relay(105) 分支必须可达（W1.6）：客户端申请中继 → 双方都收到带 token 的授权。
	viewer.Send(protocol.MsgSignalingRelay, map[string]string{"session_id": "e2e-sess"})
	relayEnvelope := viewer.Recv()
	if relayEnvelope.ID != protocol.MsgSignalingRelay {
		t.Fatalf("relay 应回 %d，实际 %d", protocol.MsgSignalingRelay, relayEnvelope.ID)
	}
	// relay 的 wire 字段也含 addr，同候选：用生成结构体逐字段断言，不用 AssertWireKeys。
	grant := harness.Decode[protocol.SignalingRelay](t, relayEnvelope)
	if grant.SessionID != "e2e-sess" || grant.Addr != testRelayAddr || grant.Port != testRelayPort ||
		grant.Token == "" || grant.ExpiresAtMs == 0 {
		t.Fatalf("relay 授权不完整或地址不是配置值：%+v", grant)
	}
	if hostRelay := host.Recv(); hostRelay.ID != protocol.MsgSignalingRelay {
		t.Fatalf("对端也应收到 relay 授权(%d)，实际 %d", protocol.MsgSignalingRelay, hostRelay.ID)
	}

	// 4d) 票发下去的同时两端各收一条中继腿的 peer_state（115，schema_rev 28）：
	// 「对端已经拿着票在去中继的路上」。它排在授权之后、心跳回包之前，必须在这里消费掉，
	// 否则下面那条"ping 回包是 112"会被它顶掉（而那不是服务端回了错的包）。
	hostState := host.Recv()
	if hostState.ID != protocol.MsgSignalingPeerState {
		t.Fatalf("授权之后应收到 peer_state(%d)，实际 %d", protocol.MsgSignalingPeerState, hostState.ID)
	}
	state := harness.Decode[protocol.SignalingPeerState](t, hostState)
	if state.Leg != protocol.PeerLegRelay || state.State != protocol.PeerStateOffering {
		t.Fatalf("中继腿 peer_state 不对：%+v", state)
	}

	// 5) ping：回包是 ping_reply（112），nonce 必须逐字节回显。
	host.Send(protocol.MsgSignalingPing, protocol.SignalingPing{Nonce: 0xDEAD, SentAtMs: 111})
	pingEnvelope := host.Recv()
	if pingEnvelope.ID != protocol.MsgSignalingPingReply {
		t.Fatalf("ping 回包 id 应为 %d（ping_reply），实际 %d",
			protocol.MsgSignalingPingReply, pingEnvelope.ID)
	}
	harness.AssertWireKeys(t, pingEnvelope, &protocol.SignalingPingReply{})
	echoed := harness.Decode[protocol.SignalingPingReply](t, pingEnvelope)
	if echoed.Nonce != 0xDEAD {
		t.Fatalf("ping nonce 回显错误：%d", echoed.Nonce)
	}
	if echoed.SentAtMs != 111 {
		t.Fatalf("ping_reply 应回显 sent_at_ms=111，实际 %d", echoed.SentAtMs)
	}
	if echoed.ServerAtMs == 0 {
		t.Fatal("ping_reply.server_at_ms 不能为 0（RTT 估算要用）")
	}
	t.Logf("ping_ok nonce=%d", echoed.Nonce)
}

// TestHeartbeatTimeoutCleansDevice 覆盖「设备掉线被 Sweep 清理」这条恢复路径。
// 日志里的 heartbeat_timeout_cleaned 由冒烟脚本消费（见 tools/test/smoke-signaling.sh）。
func TestHeartbeatTimeoutCleansDevice(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) {
		cfg.Options.HeartbeatTimeout = 100 * time.Millisecond
		cfg.SweepInterval = 10 * time.Millisecond
	})

	host := harness.Dial(t, addr)
	host.Send(protocol.MsgSignalingRegister, protocol.SignalingRegister{
		DeviceID: "e2e-ghost",
		PubKey:   []byte("pubkey"),
		PairCode: harness.PairCodeFor("e2e-ghost"),
	})
	harness.AssertWireKeys(t, host.Recv(), &protocol.SignalingRegisterReply{})

	deadline := time.Now().Add(3 * time.Second)
	for {
		viewer := harness.Dial(t, addr)
		viewer.Send(protocol.MsgSignalingConnect, protocol.SignalingConnect{SessionID: "sess-ghost", DeviceID: "e2e-ghost"})
		envelope := viewer.Recv()
		if envelope.ID == protocol.MsgSignalingError {
			if body := harness.Decode[protocol.SignalingError](t, envelope); body.Code == string(protocol.ErrorDeviceOffline) {
				t.Logf("heartbeat_timeout_cleaned device=e2e-ghost code=%s", body.Code)
				return
			}
		}
		viewer.Close()
		if time.Now().After(deadline) {
			t.Fatal("设备超时后没有被清理")
		}
		time.Sleep(20 * time.Millisecond)
	}
}

// TestErrorCodesAreWireReadable 断言错误码在 wire 上就是错误码名（不是数字）。
// 这条约束一旦破坏，三端日志与 Dart 侧解析会同时错位。
func TestErrorCodesAreWireReadable(t *testing.T) {
	addr, _ := harness.StartServer(t, nil)
	viewer := harness.Dial(t, addr)
	viewer.Send(protocol.MsgSignalingLookup, protocol.SignalingLookup{Code: "999999"})
	envelope := viewer.Recv()
	body := harness.Decode[protocol.SignalingError](t, envelope)
	if body.Code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("应回 PAIR_CODE_INVALID，实际 %q", body.Code)
	}
}

// TestClientCloseMakesServerClose 覆盖「客户端 bye → 服务端主动断开」（QA F9）。
//
// `signtool bye` 之前只打印一行本地 JSON 就 return，连接是进程退出时被系统顺手关掉的，
// 从来没验证过服务端到底有没有收尾。这里用半关闭（只关写方向）把这件事变成可断言的：
// 服务端读到 EOF 后必须关闭自己这一侧，客户端随后的读必须立刻拿到 EOF 而不是挂住。
func TestClientCloseMakesServerClose(t *testing.T) {
	for _, tr := range transports {
		tr := tr
		t.Run(tr.name, func(t *testing.T) {
			addr, _ := harness.StartServer(t, tr.mutate)
			client := tr.dial(t, addr)
			assertRegisterThenHalfClose(t, client, "e2e-bye")
			t.Logf("bye_ok transport=%s server_closed=true", tr.name)
		})
	}
}

// isClosedError 容忍「连接已被本端关闭」这类错误（不同平台的措辞不同，不做字符串精确匹配）。
func isClosedError(err error) bool {
	return err != nil && (err == io.ErrClosedPipe || err == io.ErrUnexpectedEOF)
}

// assertServerClosedAfterHalfClose 半关闭（只发 FIN）之后，服务端必须主动收尾。
//
// 三条判据：读必须失败（不是继续收消息）、不能是「3s 超时」（超时 = 服务端没收尾，
// 连接泄漏在端侧会表现为端口耗尽）、错误必须是 EOF/已关闭而不是别的乱码。
// 进程内（e2e_test.go）与真实子进程（subprocess_test.go）共用这一份断言。
func assertServerClosedAfterHalfClose(t *testing.T, client *harness.Client) {
	t.Helper()
	client.HalfClose()
	_ = client.NetConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	_, err := client.Conn.ReadMessage()
	if err == nil {
		t.Fatal("半关闭后服务端应关闭连接（读必须失败），实际读到了消息")
	}
	var netErr net.Error
	if errors.As(err, &netErr) && netErr.Timeout() {
		t.Fatalf("3s 内服务端没有关闭连接：%v", err)
	}
	if err != io.EOF && !isClosedError(err) {
		t.Fatalf("期望 EOF 或连接已关闭，实际 %v", err)
	}
}

// assertRegisterThenHalfClose 注册一个设备后立刻半关闭，断言服务端主动收尾。
//
// 抽出来是因为明文/ws/TLS 三种承载都要这同一串操作（注册 → 校验回包键集合 →
// 半关闭 → 等服务端回关）。三份拷贝的话，"忘了 AssertWireKeys"这种退化
// 只会在其中一份上发生，而它恰好决定了回包是否泄漏内部字段。
func assertRegisterThenHalfClose(t *testing.T, client *harness.Client, deviceID string) {
	t.Helper()
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest(deviceID))
	harness.AssertWireKeys(t, client.Recv(), &protocol.SignalingRegisterReply{})
	assertServerClosedAfterHalfClose(t, client)
}

// TestServerDropsConnectionOnOversizedControlFrame 是 QA F2 复现的永久回归。
//
// 200 字节 ping 在 RFC6455 里是非法的（控制帧 ≤125 字节且不得分片）。第一版实现照单全收，
// 服务端会把这 200 字节读进缓冲并继续服务；修复后必须「判协议错误 → Serve 返回 → 关连接」。
// 这条用例是承载级的：只有真握手 + 真帧才能证明断开真的发生了。
func TestServerDropsConnectionOnOversizedControlFrame(t *testing.T) {
	addr, _ := harness.StartServer(t, func(cfg *app.Config) { cfg.Transport = app.TransportWS })
	client := harness.DialWS(t, addr)
	client.Send(protocol.MsgSignalingRegister, harness.RegisterRequest("e2e-ping-flood"))
	harness.AssertWireKeys(t, client.Recv(), &protocol.SignalingRegisterReply{})

	client.WriteControlFrame(0x9, bytes.Repeat([]byte("p"), 200))
	_ = client.NetConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	if _, err := client.Conn.ReadMessage(); err == nil {
		t.Fatal("200 字节 ping 之后服务端必须断开连接，实际还能继续收到消息")
	} else {
		t.Logf("oversized_ping_disconnected err=%v", err)
	}
}
