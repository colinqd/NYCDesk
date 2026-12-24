package registry

import (
	"context"
	"errors"
	"testing"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/relaytoken"
)

// w16_test.go：W1.6「信令补齐」的 registry 级证据。
//
// 这里用**内存 Peer** 代替真实连接：Deliver 被调用就说明转推发生了，
// 比开两条 socket 更直接，也不依赖端口/时序。

// collectPeer 收**内容流**（候选 / 打洞端点 / 授权），事件流（peer_state）丢掉。
//
// schema_rev 28 起两条流分开记：现有断言写的都是「转推了几条 offer」，而事件是每次都会
// 多发的一条旁路消息，混进来只会把一个内容条数变成两个流的总和。需要事件流的用例走
// collectPeerWithStates（同一份实现，不另写一份 Peer 字面量）。
func collectPeer(id string, device DeviceID, sink *[]any) Peer {
	return collectPeerWithStates(id, device, sink, nil)
}

// collectPeerWithStates 同时记两条流：内容进 content，peer_state 进 states（nil = 丢掉）。
func collectPeerWithStates(id string, device DeviceID, content *[]any,
	states *[]protocol.SignalingPeerState) Peer {
	return Peer{
		ID:     id,
		Device: device,
		Deliver: func(msgID protocol.MsgID, body any) error {
			if msgID == protocol.MsgSignalingPeerState {
				if states != nil {
					if event, ok := body.(protocol.SignalingPeerState); ok {
						*states = append(*states, event)
					}
				}
				return nil
			}
			if content != nil {
				*content = append(*content, body)
			}
			return nil
		},
	}
}

func TestCandidateForwardsToPeerAndNotToSender(t *testing.T) {
	ctx := context.Background()

	var hostGot, viewerGot []any
	reg, hostPeer, viewerPeer := newViewerSession(t, "sess-1", &hostGot, &viewerGot)

	// 观众上报候选：只到被控端，不回给发送方。
	if err := reg.ExchangeCandidateFrom(ctx, "sess-1", viewerPeer.ID,
		Candidate{Addr: "10.0.0.9", Port: 5000, Proto: "udp"}); err != nil {
		t.Fatalf("ExchangeCandidateFrom: %v", err)
	}
	if len(hostGot) != 1 {
		t.Fatalf("被控端应收到 1 条转推候选，实际 %d", len(hostGot))
	}
	if len(viewerGot) != 0 {
		t.Fatalf("发送方不应收到自己的候选回声，实际 %d", len(viewerGot))
	}
	pushed, ok := hostGot[0].(protocol.SignalingCandidate)
	if !ok {
		t.Fatalf("转推 body 类型 = %T，期望 protocol.SignalingCandidate", hostGot[0])
	}
	if pushed.SessionID != "sess-1" || pushed.Addr != "10.0.0.9" || pushed.Port != 5000 {
		t.Fatalf("转推字段不对：%+v", pushed)
	}

	// 重复候选：幂等，不重复转推（防止两端互相回显放大）。
	if err := reg.ExchangeCandidateFrom(ctx, "sess-1", viewerPeer.ID,
		Candidate{Addr: "10.0.0.9", Port: 5000, Proto: "udp"}); err != nil {
		t.Fatalf("重复候选应幂等：%v", err)
	}
	if len(hostGot) != 1 {
		t.Fatalf("重复候选被再次转推，实际 %d 条", len(hostGot))
	}

	// 反方向：被控端上报的候选到观众。
	if err := reg.ExchangeCandidateFrom(ctx, "sess-1", hostPeer.ID,
		Candidate{Addr: "10.0.0.10", Port: 6000, Proto: "udp"}); err != nil {
		t.Fatalf("反向候选: %v", err)
	}
	if len(viewerGot) != 1 {
		t.Fatalf("观众应收到 1 条反向候选，实际 %d", len(viewerGot))
	}
}

func TestRelayToDeliversGrantToAllPeers(t *testing.T) {
	ctx := context.Background()
	var hostGot, viewerGot []any
	reg, _, viewerPeer, clock := newViewerSessionWith(t, withRelay, "sess-relay", &hostGot, &viewerGot)

	grant, err := reg.RelayTo(ctx, "sess-relay", viewerPeer)
	if err != nil {
		t.Fatalf("RelayTo: %v", err)
	}
	if grant.Addr != "relay.nycdesk.test" || grant.Port != 3002 {
		t.Fatalf("授权地址应取自配置，实际 %s:%d", grant.Addr, grant.Port)
	}
	if len(hostGot) != 1 || len(viewerGot) != 1 {
		t.Fatalf("两端都应收到 1 条授权，实际 host=%d viewer=%d", len(hostGot), len(viewerGot))
	}

	pushed := func(body any) protocol.SignalingRelay {
		t.Helper()
		relay, ok := body.(protocol.SignalingRelay)
		if !ok {
			t.Fatalf("授权 body 类型 = %T", body)
		}
		if relay.SessionID != "sess-relay" {
			t.Fatalf("授权 session 不对：%q", relay.SessionID)
		}
		if relay.Addr != "relay.nycdesk.test" || relay.Port != 3002 || relay.Token == "" {
			t.Fatalf("授权字段不完整：%+v", relay)
		}
		return relay
	}
	hostGrant := pushed(hostGot[0])
	viewerGrant := pushed(viewerGot[0])

	// 两端必须是**两张不同的票**：票据一次性，共用就等于只有先连的一端能进。
	if hostGrant.Token == viewerGrant.Token {
		t.Fatal("两端拿到同一张票：一次性票据无法被两方各用一次")
	}

	verifier := relaytoken.NewVerifier(testRelaySecret, clock.Now)

	// 角色绑定：host 票占 host 位，viewer 票占 viewer 位，互相顶替必须拒。
	if _, err := verifier.Redeem(hostGrant.Token, relaytoken.RedeemRequest{
		SessionID: "sess-relay", Role: relaytoken.RoleViewer,
	}); !errors.Is(err, relaytoken.ErrRoleMismatch) {
		t.Fatalf("host 票顶 viewer 位应被拒，实际 %v", err)
	}
	hostClaims, err := verifier.Redeem(hostGrant.Token, relaytoken.RedeemRequest{
		SessionID: "sess-relay", Role: relaytoken.RoleHost,
	})
	if err != nil {
		t.Fatalf("host 票应可兑换：%v", err)
	}
	if hostClaims.HostDevice != "dev-host" || hostClaims.Role != relaytoken.RoleHost {
		t.Fatalf("host 票内容不对：%+v", hostClaims)
	}

	// 跨会话挪用：同一张票拿去加入别的会话必须拒。
	if _, err := verifier.Redeem(viewerGrant.Token, relaytoken.RedeemRequest{
		SessionID: "sess-other", Role: relaytoken.RoleViewer,
	}); !errors.Is(err, relaytoken.ErrSessionMismatch) {
		t.Fatalf("跨会话挪用应被拒，实际 %v", err)
	}
	if _, err := verifier.Redeem(viewerGrant.Token, relaytoken.RedeemRequest{
		SessionID: "sess-relay", Role: relaytoken.RoleViewer,
	}); err != nil {
		t.Fatalf("viewer 票应可兑换：%v", err)
	}
	// 重放：同一张票第二次必须拒。
	if _, err := verifier.Redeem(viewerGrant.Token, relaytoken.RedeemRequest{
		SessionID: "sess-relay", Role: relaytoken.RoleViewer,
	}); !errors.Is(err, relaytoken.ErrReplay) {
		t.Fatalf("重放应被拒，实际 %v", err)
	}
}

func TestConnectWithPeerPubKeyTOFU(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()
	registerDevice(t, reg, "dev-host")

	// 观众用自己的公钥注册，形成 TOFU 绑定。
	requesterPubKey := []byte{0xAA, 0xBB, 0xCC}
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-viewer", PubKey: requesterPubKey, PairCode: testPairCode("dev-viewer"),
	}); err != nil {
		t.Fatalf("Register viewer: %v", err)
	}
	viewerPeer := Peer{ID: "p-view", Device: "dev-viewer"}

	// 1) 公钥不符 → IDENTITY_CHANGED（schema_rev 9：一等错误码，不再是 AUTH_FAILED 文案标记）。
	err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-bad", Target: "dev-host",
		Requester: viewerPeer, RequesterPubKey: []byte{0x00, 0x00},
	})
	if !errors.Is(err, protocol.ErrorIdentityChanged) {
		t.Fatalf("公钥不符应 IDENTITY_CHANGED，实际 %v", err)
	}

	// 2) 公钥一致 → 通过。
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-ok", Target: "dev-host",
		Requester: viewerPeer, RequesterPubKey: requesterPubKey,
	}); err != nil {
		t.Fatalf("公钥一致应通过：%v", err)
	}

	// 3) 声明了公钥但请求方未注册 → AUTH_FAILED（不能静默接受）。
	err = reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-anon", Target: "dev-host",
		Requester: Peer{ID: "p-anon"}, RequesterPubKey: []byte{0x01},
	})
	if !errors.Is(err, protocol.ErrorAuthFailed) {
		t.Fatalf("未注册请求方携带公钥应 AUTH_FAILED，实际 %v", err)
	}

	// 4) 兼容：不带公钥的旧客户端仍然可用（身份未声明，不绑定）。
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-legacy", Target: "dev-host",
		Requester: Peer{ID: "p-legacy"},
	}); err != nil {
		t.Fatalf("不带公钥的旧形态不应被拒绝：%v", err)
	}
}

func TestRestartInvalidatesOldSessionAndLookupStillWorks(t *testing.T) {
	ctx := context.Background()
	reg1, _ := newTestRegistry(t, nil)
	hostReply := registerDevice(t, reg1, "dev-host")

	if _, err := reg1.Lookup(ctx, LookupRequest{Code: hostReply.PairCode, RemoteAddr: "203.0.113.110:9000"}); err != nil {
		t.Fatalf("重启前 lookup 应成功：%v", err)
	}
	if err := reg1.Connect(ctx, "sess-old", "dev-host", "10.0.0.2"); err != nil {
		t.Fatalf("重启前 connect 应成功：%v", err)
	}
	if err := reg1.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}

	// 「进程重启」= 全新的 Registry，内存状态全部丢失。
	reg2, _ := newTestRegistry(t, nil)

	// 旧 session 必须不存在（不能出现跨进程影子会话）。
	if err := reg2.ExchangeCandidate(ctx, "sess-old", Candidate{Addr: "10.0.0.9", Port: 1, Proto: "udp"}); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("重启后旧 session 应 DEVICE_OFFLINE，实际 %v", err)
	}
	// 旧配对码也必须失效。
	if _, err := reg2.Lookup(ctx, LookupRequest{Code: hostReply.PairCode, RemoteAddr: "203.0.113.111:9000"}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("重启后旧配对码应 PAIR_CODE_INVALID，实际 %v", err)
	}
	// 重新注册 + lookup 必须可达（重启不是死路）。
	freshReply := registerDevice(t, reg2, "dev-host")
	lookup, err := reg2.Lookup(ctx, LookupRequest{Code: freshReply.PairCode, RemoteAddr: "203.0.113.112:9000"})
	if err != nil {
		t.Fatalf("重启后重新 lookup 应成功：%v", err)
	}
	if lookup.Device.ID != "dev-host" {
		t.Fatalf("重启后查到的设备不对：%q", lookup.Device.ID)
	}
	// 新 session 可用。
	if err := reg2.Connect(ctx, "sess-new", "dev-host", ""); err != nil {
		t.Fatalf("重启后新 session 应可建立：%v", err)
	}
	if err := reg2.ExchangeCandidate(ctx, "sess-new", Candidate{Addr: "10.0.0.9", Port: 1, Proto: "udp"}); err != nil {
		t.Fatalf("重启后新 session 应可交换候选：%v", err)
	}
}

// S-15②：多 viewer 会话里每张 viewer 票的 ViewerDevice 必须是它自己的设备，
// 不能都写成第一个 viewer 的设备（审计日志会标错设备）。
func TestRelayToUsesPerViewerDeviceInClaims(t *testing.T) {
	ctx := context.Background()
	reg, clock := newTestRegistry(t, withRelay)
	registerDevice(t, reg, "dev-host")
	var hostGot, viewer1Got, viewer2Got []any
	host := collectPeer("p-host", "dev-host", &hostGot)
	viewer1 := collectPeer("p-view-1", "dev-view-1", &viewer1Got)
	viewer2 := collectPeer("p-view-2", "dev-view-2", &viewer2Got)
	if err := reg.AttachPeer(ctx, host); err != nil {
		t.Fatalf("AttachPeer(host): %v", err)
	}
	for _, viewer := range []Peer{viewer1, viewer2} {
		if err := reg.ConnectWithPeer(ctx, ConnectRequest{
			SessionID: "sess-multi", Target: "dev-host", Requester: viewer,
		}); err != nil {
			t.Fatalf("ConnectWithPeer(%s): %v", viewer.ID, err)
		}
	}
	if _, err := reg.RelayTo(ctx, "sess-multi", viewer1); err != nil {
		t.Fatalf("RelayTo: %v", err)
	}
	verifier := relaytoken.NewVerifier(testRelaySecret, clock.Now)
	claimsFor := func(label string, sink []any, role relaytoken.Role) relaytoken.Claims {
		t.Helper()
		if len(sink) != 1 {
			t.Fatalf("%s 应收到 1 条授权，实际 %d", label, len(sink))
		}
		relay, ok := sink[0].(protocol.SignalingRelay)
		if !ok {
			t.Fatalf("%s 授权 body 类型 = %T", label, sink[0])
		}
		claims, err := verifier.Redeem(relay.Token, relaytoken.RedeemRequest{SessionID: "sess-multi", Role: role})
		if err != nil {
			t.Fatalf("%s 兑换失败：%v", label, err)
		}
		return claims
	}
	hostClaims := claimsFor("host", hostGot, relaytoken.RoleHost)
	if hostClaims.HostDevice != "dev-host" || hostClaims.ViewerDevice != "" {
		t.Fatalf("host 票 claims 不对：%+v", hostClaims)
	}
	for label, tc := range map[string]struct {
		sink   []any
		device string
	}{
		"viewer1": {viewer1Got, "dev-view-1"},
		"viewer2": {viewer2Got, "dev-view-2"},
	} {
		claims := claimsFor(label, tc.sink, relaytoken.RoleViewer)
		if claims.ViewerDevice != tc.device {
			t.Fatalf("%s 票的 ViewerDevice = %q，期望 %q", label, claims.ViewerDevice, tc.device)
		}
	}
}
