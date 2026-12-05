package registry

import (
	"context"
	"errors"
	"testing"

	"nycdesk/signaling/internal/protocol"
)

// punch_test.go：schema_rev 23 的服务器撮合证据（NYCD-147）。
//
// 这里刻意只验**服务端该负责的那一半**：端点存得住、转推只发对面、回执带对端现状、
// 重来一次要覆盖而不是去重。打洞本身（UDP 探测、NAPT）不在这里 —— U 层由
// tests/native/udp_punch_test.cpp 的 NAT 替身覆盖，真机 DEFERRED。

func punchViewer() PunchEndpoint {
	return PunchEndpoint{
		ObservedAddr: "203.0.113.7", ObservedPort: 41000, LocalPort: 52000,
		Supports: true, Ticket: 0xA1B2C3D4E5F60718,
	}
}

func punchHost() PunchEndpoint {
	return PunchEndpoint{
		ObservedAddr: "198.51.100.9", ObservedPort: 42000, LocalPort: 53000,
		Supports: true, Ticket: 0, // 被控端不生成票据，回填主控端的那一个
	}
}

// newPunchSession 起一个"被控端已注册 + 主控端已 connect + 两端都已 AttachPeer"的会话。
func newPunchSession(t *testing.T) (Registry, Peer, Peer, *[]any, *[]any) {
	t.Helper()
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()

	registerDevice(t, reg, "dev-host")
	var hostGot, viewerGot []any
	hostPeer := collectPeer("p-host", "dev-host", &hostGot)
	viewerPeer := collectPeer("p-view", "", &viewerGot)
	if err := reg.AttachPeer(ctx, hostPeer); err != nil {
		t.Fatalf("AttachPeer(host): %v", err)
	}
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-punch", Target: "dev-host", Requester: viewerPeer,
	}); err != nil {
		t.Fatalf("ConnectWithPeer: %v", err)
	}
	return reg, hostPeer, viewerPeer, &hostGot, &viewerGot
}

func TestPunchOfferRelaysToPeerAndReportsMatch(t *testing.T) {
	reg, hostPeer, viewerPeer, hostGot, viewerGot := newPunchSession(t)
	ctx := context.Background()

	// 主控端先 offer：服务器手上还没有被控端的端点 → matched=false，且不给自己回声。
	result, err := reg.SubmitPunch(ctx, "sess-punch", viewerPeer.ID, punchViewer())
	if err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	if result.Matched {
		t.Fatalf("对端还没 offer，matched 应为 false，实际 true（会骗客户端提前开始探测）")
	}
	if len(*hostGot) != 1 {
		t.Fatalf("被控端应收到 1 条转推 offer，实际 %d", len(*hostGot))
	}
	if len(*viewerGot) != 0 {
		t.Fatalf("发送方不应收到自己的 offer 回声，实际 %d", len(*viewerGot))
	}
	pushed, ok := (*hostGot)[0].(protocol.SignalingPunchOffer)
	if !ok {
		t.Fatalf("转推 body 类型 = %T，期望 protocol.SignalingPunchOffer", (*hostGot)[0])
	}
	if pushed.SessionID != "sess-punch" || pushed.Endpoint.ObservedPort != 41000 ||
		pushed.Endpoint.Ticket != 0xA1B2C3D4E5F60718 {
		t.Fatalf("转推端点字段不对：%+v", pushed)
	}

	// 被控端再 offer：这次必须带出主控端的端点（省掉一个来回），并把被控端端点推给主控端。
	result, err = reg.SubmitPunch(ctx, "sess-punch", hostPeer.ID, punchHost())
	if err != nil {
		t.Fatalf("SubmitPunch(host): %v", err)
	}
	if !result.Matched {
		t.Fatalf("主控端已 offer 过，matched 应为 true")
	}
	if result.Peer.ObservedAddr != "203.0.113.7" || result.Peer.ObservedPort != 41000 {
		t.Fatalf("回执里的对端端点不对：%+v", result.Peer)
	}
	if len(*viewerGot) != 1 {
		t.Fatalf("主控端应收到 1 条被控端 offer，实际 %d", len(*viewerGot))
	}
	back, ok := (*viewerGot)[0].(protocol.SignalingPunchOffer)
	if !ok || back.Endpoint.ObservedPort != 42000 {
		t.Fatalf("主控端收到的被控端端点不对：%T %+v", (*viewerGot)[0], (*viewerGot)[0])
	}
}

// 重复 offer 必须覆盖并再次转推。
//
// 这条与候选地址的幂等语义**相反**，是刻意的：候选是静态地址，重复上报是噪声；
// 打洞端点是"这次会话的 NAT 映射"，断线重打洞会带新 ticket、新端口，去重会让对端
// 永远拿旧票据，表现为"重连之后再也打不通"。
func TestPunchOfferOverwritesInsteadOfDeduping(t *testing.T) {
	reg, _, viewerPeer, hostGot, _ := newPunchSession(t)
	ctx := context.Background()

	if _, err := reg.SubmitPunch(ctx, "sess-punch", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("首次 SubmitPunch: %v", err)
	}
	again := punchViewer()
	again.Ticket = 0x1111222233334444
	again.ObservedPort = 41111
	if _, err := reg.SubmitPunch(ctx, "sess-punch", viewerPeer.ID, again); err != nil {
		t.Fatalf("重复 SubmitPunch: %v", err)
	}
	if len(*hostGot) != 2 {
		t.Fatalf("重打洞必须再次转推（新票据），实际只转了 %d 次", len(*hostGot))
	}
	last := (*hostGot)[1].(protocol.SignalingPunchOffer)
	if last.Endpoint.Ticket != 0x1111222233334444 || last.Endpoint.ObservedPort != 41111 {
		t.Fatalf("转推的不是新的端点：%+v", last.Endpoint)
	}
}

// supports=false 也要照转：吞掉它会把"对方不支持打洞"变成 3 秒超时。
func TestPunchOfferRelaysUnsupportedEndpoint(t *testing.T) {
	reg, hostPeer, viewerPeer, _, viewerGot := newPunchSession(t)
	ctx := context.Background()

	if _, err := reg.SubmitPunch(ctx, "sess-punch", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("viewer offer: %v", err)
	}
	unsupported := PunchEndpoint{Supports: false}
	result, err := reg.SubmitPunch(ctx, "sess-punch", hostPeer.ID, unsupported)
	if err != nil {
		t.Fatalf("host offer: %v", err)
	}
	if !result.Matched || result.Peer.ObservedPort != 41000 {
		t.Fatalf("回执应带出主控端端点且 matched=true：%+v", result)
	}
	if len(*viewerGot) != 1 {
		t.Fatalf("主控端应收到「不支持」的那条 offer，实际 %d", len(*viewerGot))
	}
	if got := (*viewerGot)[0].(protocol.SignalingPunchOffer); got.Endpoint.Supports {
		t.Fatalf("不支持的状态没转给对端：%+v", got.Endpoint)
	}
}

func TestPunchOfferWithoutSessionIsDeviceOffline(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	_, err := reg.SubmitPunch(context.Background(), "sess-absent", "p-x", punchViewer())
	if !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("会话不存在应返回 DEVICE_OFFLINE，实际 %v", err)
	}
}

// 连接消失后它报过的端点必须一起消失：留着会让重连的一端拿到一个必然打不通的旧端口。
func TestPunchEndpointDroppedWithPeer(t *testing.T) {
	reg, hostPeer, viewerPeer, _, _ := newPunchSession(t)
	ctx := context.Background()

	if _, err := reg.SubmitPunch(ctx, "sess-punch", hostPeer.ID, punchHost()); err != nil {
		t.Fatalf("host offer: %v", err)
	}
	reg.DetachPeer(ctx, hostPeer.ID)

	result, err := reg.SubmitPunch(ctx, "sess-punch", viewerPeer.ID, punchViewer())
	if err != nil {
		t.Fatalf("viewer offer: %v", err)
	}
	if result.Matched {
		t.Fatalf("对端连接已断，matched 应为 false，实际带出了 %+v", result.Peer)
	}
}
