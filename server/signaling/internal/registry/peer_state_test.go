package registry

import (
	"context"
	"testing"
	"time"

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

// peerStateSink 记一条连接上的两条流：内容（其他消息）与 peer_state 事件。
type peerStateSink struct {
	events []protocol.SignalingPeerState
	other  []protocol.MsgID
}

// newPeerStateSession 建一个 host+viewer 的会话，两个连接各自把 peer_state 记进自己的 sink。
func newPeerStateSession(t *testing.T, sessionID SessionID) (Registry, Peer, Peer, *peerStateSink, *peerStateSink) {
	t.Helper()
	reg, _ := newTestRegistry(t, nil)
	ctx := context.Background()
	registerDevice(t, reg, "dev-host")
	hostSink, viewerSink := &peerStateSink{}, &peerStateSink{}
	hostPeer := collectPeerWithStates("p-host", "dev-host", nil, &hostSink.events)
	viewerPeer := collectPeerWithStates("p-view", "", nil, &viewerSink.events)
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

// 对端声明不支持打洞（supports=false）→ 会话里的另一端**当场**收到 refused，且只发一次。
//
// 口径（PR #3 review #3 起）：判据是「已知端点里存在不支持者」，与谁先报无关。所以不支持
// 的那一端一报，另一端立刻就知道这条腿没意义 —— 不必先等它自己也报一遍。
func TestPeerStateRefusedWhenPeerDoesNotSupportPunch(t *testing.T) {
	ctx := context.Background()
	reg, hostPeer, viewerPeer, _, viewerSink := newPeerStateSession(t, "sess-ps-refuse")

	noPunch := punchHost()
	noPunch.Supports = false
	if _, err := reg.SubmitPunch(ctx, "sess-ps-refuse", hostPeer.ID, noPunch); err != nil {
		t.Fatalf("SubmitPunch(host): %v", err)
	}
	if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused) != 1 {
		t.Fatalf("对端声明不支持时，另一端应立刻收到 1 条 punch/Refused，实际 %+v", viewerSink.events)
	}

	// 主控端随后报自己支持：refused 不该重复发（重复会让界面把同一件事当成新事件）。
	if _, err := reg.SubmitPunch(ctx, "sess-ps-refuse", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	if got := countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused); got != 1 {
		t.Fatalf("refused 重复发了：共 %d 条", got)
	}
	// 同时仍会收到 peer_arrived（两端都报过端点）—— 两条事实并存，由客户端决定先信谁。
	if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived) != 1 {
		t.Fatalf("两端都报过端点，应同时收到 1 条 peer_arrived，实际 %+v", viewerSink.events)
	}
}

// refused 的判定必须与提交顺序无关（PR #3 review #3）。
//
// 两种顺序在线上都真实存在：主控端先报（STUN 完才报），或宿主先收到 offer 再回。
// 判据只看"已知端点里有没有不支持的那一个"，不看它是谁在第几步报的。
func TestPeerStateRefusedRegardlessOfOrder(t *testing.T) {
	ctx := context.Background()

	t.Run("主控端先报、宿主后报不支持", func(t *testing.T) {
		reg, hostPeer, viewerPeer, _, viewerSink := newPeerStateSession(t, "sess-refuse-order-a")
		if _, err := reg.SubmitPunch(ctx, "sess-refuse-order-a", viewerPeer.ID, punchViewer()); err != nil {
			t.Fatalf("SubmitPunch(viewer): %v", err)
		}
		noPunch := punchHost()
		noPunch.Supports = false
		if _, err := reg.SubmitPunch(ctx, "sess-refuse-order-a", hostPeer.ID, noPunch); err != nil {
			t.Fatalf("SubmitPunch(host): %v", err)
		}
		if countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused) != 1 {
			t.Fatalf("后报的不支持者也要让对端收到 refused，实际 %+v", viewerSink.events)
		}
	})

	t.Run("双方都支持时不得凭空发 refused", func(t *testing.T) {
		reg, hostPeer, viewerPeer, hostSink, viewerSink := newPeerStateSession(t, "sess-refuse-order-b")
		if _, err := reg.SubmitPunch(ctx, "sess-refuse-order-b", viewerPeer.ID, punchViewer()); err != nil {
			t.Fatalf("SubmitPunch(viewer): %v", err)
		}
		if _, err := reg.SubmitPunch(ctx, "sess-refuse-order-b", hostPeer.ID, punchHost()); err != nil {
			t.Fatalf("SubmitPunch(host): %v", err)
		}
		if n := countState(viewerSink, protocol.PeerLegPunch, protocol.PeerStateRefused) +
			countState(hostSink, protocol.PeerLegPunch, protocol.PeerStateRefused); n != 0 {
			t.Fatalf("两端都支持打洞时不该有 refused，实际 %d 条", n)
		}
	})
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

// 被 sweep 掉的连接不得把自己的打洞端点留在会话里（COL-248 review #1）。
//
// 现场形态：一端连接超时被 Sweep 清掉，会话还在（会话的宿主没问题），而它上报过的
// punch 端点留在 session.punch 里。下一个连接来 offer 时，服务器会把**上一条连接**的端点
// 当成"对端"回执出去：matched=true、endpoint 是旧 NAT 映射，还会给对面发一条 peer_arrived。
// 这正是本轮要消灭的「状态串位」，只是换了个入口。
//
// 判据用"新连接该看到什么"来写，不写内部字段：新连接 offer 必须 matched=false，且对面
// 不该收到第二条 peer_arrived（前一条在旧连接 offer 时已经发过）。
func TestSweepDropsPunchEntriesOfSweptPeer(t *testing.T) {
	ctx := context.Background()
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-host")
	viewerDevice := registerDevice(t, reg, "dev-viewer")

	hostSink, viewerSink := &peerStateSink{}, &peerStateSink{}
	hostPeer := collectPeerWithStates("p-host", "dev-host", nil, &hostSink.events)
	viewerPeer := collectPeerWithStates("p-view", "dev-viewer", nil, &viewerSink.events)
	if err := reg.AttachPeer(ctx, hostPeer); err != nil {
		t.Fatalf("AttachPeer(host): %v", err)
	}
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-sweep", Target: "dev-host", Requester: viewerPeer,
	}); err != nil {
		t.Fatalf("ConnectWithPeer: %v", err)
	}
	// 旧连接交过端点：此时会话里有 p-view 的端点，对面收到 offering。
	if _, err := reg.SubmitPunch(ctx, "sess-sweep", viewerPeer.ID, punchViewer()); err != nil {
		t.Fatalf("SubmitPunch(viewer): %v", err)
	}
	arrivedBefore := countState(hostSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived)

	// 这段连接的心跳停了：Sweep 把设备与连接一起清掉，会话本身（宿主还在）保留。
	// 宿主先补一次心跳：不然它也会被判超时，会话会被整条删掉，这条用例就测不到"残留"。
	clock.Advance(heartbeatWindow(t, reg) + time.Second)
	if err := reg.Heartbeat(ctx, "dev-host"); err != nil {
		t.Fatalf("Heartbeat(host): %v", err)
	}
	if removed := reg.Sweep(ctx); removed == 0 {
		t.Fatalf("超时的设备没有被清理（用例前提不成立）")
	}
	_ = viewerDevice

	// 新连接（新 peer id）进同一个会话并 offer：它必须看到 matched=false。
	fresh := collectPeerWithStates("p-view2", "", nil, &viewerSink.events)
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-sweep", Target: "dev-host", Requester: fresh,
	}); err != nil {
		t.Fatalf("ConnectWithPeer(fresh): %v", err)
	}
	result, err := reg.SubmitPunch(ctx, "sess-sweep", fresh.ID, punchViewer())
	if err != nil {
		t.Fatalf("SubmitPunch(fresh): %v", err)
	}
	if result.Matched {
		t.Fatalf("新连接被匹配到**已被清理**的旧连接端点上（%+v）—— 旧 NAT 映射会串到新会话", result.Peer)
	}
	if got := countState(hostSink, protocol.PeerLegPunch, protocol.PeerStatePeerArrived); got != arrivedBefore {
		t.Fatalf("清理之后又多发了 peer_arrived（前 %d 条、后 %d 条）：对面会以为新对端已经报过端点", arrivedBefore, got)
	}
}
