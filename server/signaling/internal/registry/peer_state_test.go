package registry

import (
	"context"
	"testing"

	"nycdesk/signaling/internal/protocol"
)

// peer_state_test.go：signaling.peer_state（schema_rev 28 / COL-248）的服务端证据。
//
// 只验服务器**该负责的那一半**：三个时刻各自真的发出一条给对的连接、带的字段对、
// 重复提交不重复发。两端怎么用这些事件（停止打洞/延长中继等待）在 native 与 Dart 侧。
//
// 为什么每条用例都要同时断言「收到了什么」和「**没有**收到什么」：一个只会多发事件的
// 实现（例如每次重打洞都发 peer_arrived）在"收到了 PeerArrived"这条断言下照样是绿的，
// 而它会让主控端每次都把界面状态重置一遍 —— 那正是本轮要消灭的那类抖动。

// peerStateSink 记录 peer_state 事件的连接（其余消息照样收进 sink，便于断言没有串台）。
type peerStateSink struct {
	events []protocol.SignalingPeerState
	other  []protocol.MsgID
}

func collectPeerStates(id string, device DeviceID, sink *peerStateSink) Peer {
	return Peer{
		ID:     id,
		Device: device,
		Deliver: func(msgID protocol.MsgID, body any) error {
			if msgID == protocol.MsgSignalingPeerState {
				if event, ok := body.(protocol.SignalingPeerState); ok {
					sink.events = append(sink.events, event)
					return nil
				}
			}
			sink.other = append(sink.other, msgID)
			return nil
		},
	}
}

// newPeerStateSession 建一个 host+viewer 的会话，两个连接各自把 peer_state 记进自己的 sink。
func newPeerStateSession(t *testing.T, sessionID SessionID) (Registry, Peer, Peer, *peerStateSink, *peerStateSink) {
	t.Helper()
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()
	registerDevice(t, reg, "dev-host")
	hostSink, viewerSink := &peerStateSink{}, &peerStateSink{}
	hostPeer := collectPeerStates("p-host", "dev-host", hostSink)
	viewerPeer := collectPeerStates("p-view", "", viewerSink)
	if err := reg.AttachPeer(ctx, hostPeer); err != nil {
		t.Fatalf("AttachPeer(host): %v", err)
	}
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: sessionID, Target: "dev-host", Requester: viewerPeer,
	}); err != nil {
		t.Fatalf("ConnectWithPeer: %v", err)
	}
	return reg, hostPeer, viewerPeer, hostSink, viewerSink
}

// 时刻 1：一端提交 punch_offer → 另一端收到 leg=punch / state=offering。
func TestPeerStateOfferingWhenOneSideOffers(t *testing.T) {
	ctx := context.Background()
	reg, _, viewerPeer, hostSink, viewerSink := newPeerStateSession(t, "sess-ps-offer")

	if _, err := reg.SubmitPunch(ctx, "sess-ps-offer", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch: %v", err)
	}

	if len(hostSink.events) != 1 {
		t.Fatalf("被控端应收到 1 条 peer_state，实际 %d：%+v", len(hostSink.events), hostSink.events)
	}
	event := hostSink.events[0]
	if event.Leg != protocol.PeerLegPunch || event.State != protocol.PeerStateOffering {
		t.Fatalf("事件 = leg=%s state=%s，期望 punch/Offering", event.Leg, event.State)
	}
	if event.SessionID != "sess-ps-offer" || event.AtMs == 0 {
		t.Fatalf("事件字段不全：session=%q at_ms=%d（at_ms 缺了就没法与时序日志对照）", event.SessionID, event.AtMs)
	}
	// 提交方不该收到"自己 offering"这件事：它本来就知道自己刚交了。
	if len(viewerSink.events) != 0 {
		t.Fatalf("提交方不应收到自己的 offering，实际 %+v", viewerSink.events)
	}
}

// 时刻 2：两端都提交了 punch_offer → **两端**各收到一条 peer_arrived；再提交一次不重发。
func TestPeerStateArrivedWhenBothSidesOffered(t *testing.T) {
	ctx := context.Background()
	reg, hostPeer, viewerPeer, hostSink, viewerSink := newPeerStateSession(t, "sess-ps-arrive")

	if _, err := reg.SubmitPunch(ctx, "sess-ps-arrive", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	if _, err := reg.SubmitPunch(ctx, "sess-ps-arrive", hostPeer.ID, punchHost()); err != nil {
		t.Fatalf("SubmitPunch(host): %v", err)
	}

	for name, sink := range map[string]*peerStateSink{"host": hostSink, "viewer": viewerSink} {
		states := statesOf(sink, protocol.PeerLegPunch)
		if !containsState(states, protocol.PeerStatePeerArrived) {
			t.Fatalf("%s 端没有收到 punch/PeerArrived，实际 %v", name, states)
		}
	}

	// 重打洞（同一端再提交一次）**不得**再发 peer_arrived：那会让主控端把一次正常的
	// 重新打洞当成新的"对端到了"，界面状态被重置回"连接中"。
	before := countState(hostSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived)
	if _, err := reg.SubmitPunch(ctx, "sess-ps-arrive", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer, repeat): %v", err)
	}
	after := countState(hostSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived)
	if after != before {
		t.Fatalf("重复提交重发了 peer_arrived：前 %d 条、后 %d 条（只该在第一次成立时发）", before, after)
	}
}

// 时刻 3：一端断开 → 另一端收到 leg=punch/state=peer_lost，且断开的那端不再收到任何东西。
func TestPeerStateLostWhenOneSideDetaches(t *testing.T) {
	ctx := context.Background()
	reg, hostPeer, viewerPeer, hostSink, viewerSink := newPeerStateSession(t, "sess-ps-lost")

	if _, err := reg.SubmitPunch(ctx, "sess-ps-lost", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	if _, err := reg.SubmitPunch(ctx, "sess-ps-lost", hostPeer.ID, punchHost()); err != nil {
		t.Fatalf("SubmitPunch(host): %v", err)
	}
	hostBefore, viewerBefore := len(hostSink.events), len(viewerSink.events)

	reg.DetachPeer(ctx, viewerPeer.ID)

	hostNew := hostSink.events[hostBefore:]
	if len(hostNew) != 1 {
		t.Fatalf("被控端应收到 1 条 peer_lost，实际 %d：%+v", len(hostNew), hostNew)
	}
	if hostNew[0].Leg != protocol.PeerLegPunch || hostNew[0].State != protocol.PeerStatePeerLost {
		t.Fatalf("事件 = leg=%s state=%s，期望 punch/PeerLost", hostNew[0].Leg, hostNew[0].State)
	}
	if len(viewerSink.events) != viewerBefore {
		t.Fatalf("已断开的连接不应再收到事件，实际多出 %+v", viewerSink.events[viewerBefore:])
	}
}

// 对端声明不支持打洞（supports=false）→ hurt 之外那一端收到 refused，而不是白等一个预算。
func TestPeerStateRefusedWhenPeerDoesNotSupportPunch(t *testing.T) {
	ctx := context.Background()
	reg, hostPeer, viewerPeer, hostSink, viewerSink := newPeerStateSession(t, "sess-ps-refuse")

	noPunch := punchHost()
	noPunch.Supports = false
	if _, err := reg.SubmitPunch(ctx, "sess-ps-refuse", hostPeer.ID, noPunch); err != nil {
		t.Fatalf("SubmitPunch(host): %v", err)
	}
	// 主机先声明不支持：此时主控端还没 offer，服务器替它记下"这一端说不行"。
	if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused) != 0 {
		t.Fatalf("对端还没上报时不该凭空说 refused：%+v", viewerSink.events)
	}
	if _, err := reg.SubmitPunch(ctx, "sess-ps-refuse", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused) != 1 {
		t.Fatalf("主控端应收到 1 条 punch/Refused，实际 %+v", viewerSink.events)
	}
	// 同时也会收到 peer_arrived（两端都报过端点）—— 两条事实并存，由客户端决定先信谁。
	if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived) != 1 {
		t.Fatalf("两端都报过端点，应同时收到 1 条 peer_arrived，实际 %+v", viewerSink.events)
	}
	_ = hostSink
}

func statesOf(sink *peerStateSink, leg protocol.PeerLeg) []protocol.PeerState {
	states := make([]protocol.PeerState, 0, len(sink.events))
	for _, event := range sink.events {
		if event.Leg == leg {
			states = append(states, event.State)
		}
	}
	return states
}

func containsState(states []protocol.PeerState, want protocol.PeerState) bool {
	for _, state := range states {
		if state == want {
			return true
		}
	}
	return false
}

func countState(sink *peerStateSink, leg protocol.PeerLeg, want protocol.PeerState) int {
	count := 0
	for _, event := range sink.events {
		if event.Leg == leg && event.State == want {
			count++
		}
	}
	return count
}
