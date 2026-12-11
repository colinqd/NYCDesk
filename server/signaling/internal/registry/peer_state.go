package registry

import (
	"nycdesk/signaling/internal/protocol"
)

// 对端状态事件（signaling.peer_state，schema_rev 28 / COL-248）。
//
// 为什么这一层要主动说话：以前两端靠各自的秒数猜「对端还会不会来」（宿主等中继配对
// 约 7 秒、主控端 8 秒），任何一端慢一拍就把一条本来能成的路径判死。服务器本来就看得见
// 全部事实（谁交过 punch_offer、中继票发给了谁、谁断开了），把它推成事件之后，时间只
// 剩下兜底那一个用途（票据过期）。
//
// 边界（与 candidate 转推同一条）：服务器只报告**它自己观察到的事**，不推断对端网络
// 状况。所以 peer_arrived 在这里的含义是「这次会话的两端都交过打洞端点」，不是
// 「UDP 一定打得通」——打洞成不成只有两端自己知道（p2p_path 日志）。

// peerStateEvent 构造一条事件。时钟取 r.opts.Now：与心跳/过期用的是同一个可注入时钟，
// 单测因此能钉住 at_ms。
func (r *registry) peerStateEvent(sid SessionID, leg protocol.PeerLeg, state protocol.PeerState) protocol.SignalingPeerState {
	return protocol.SignalingPeerState{
		SessionID: string(sid),
		Leg:       leg,
		State:     state,
		AtMs:      millis(r.opts.Now()),
	}
}

// deliverPeerState 把同一条事件发给一组连接。解锁之后调用（锁内不做 IO）。
func deliverPeerState(peers []Peer, event protocol.SignalingPeerState) {
	deliverAll(peers, protocol.MsgSignalingPeerState, event)
}
