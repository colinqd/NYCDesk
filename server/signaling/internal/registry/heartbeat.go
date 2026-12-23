package registry

import (
	"time"

	"nycdesk/signaling/internal/protocol"
)

// 心跳与清理。
//
// 语义（P0 冻结）：
//   * 设备注册时 LastSeen = now；
//   * 每次 Heartbeat / 连接活动刷新 LastSeen；
//   * Sweep 把「now - LastSeen > HeartbeatTimeout」的设备整条删除，同时删掉
//     它的配对码与会话（设备没了，会话不可能还有意义）；
//   * 已过期但设备还在的配对码也顺便删掉（防止码表无限增长）。
//
// 超时长度**来自协议生成物**，不在这里写数字。
//
// 为什么不再用 heartbeat_ms × heartbeat_miss（3s × 3 = 9s，2026-12-02 改）：
// 那一对常量是**会话通道**的存活判定 —— 会话断了要尽快重连，9s 判死是对的。信令注册
// 是另一回事：它是一条长期空闲的连接，判死的代价是「这台机器从所有主控端视野里消失，
// 而且要人去重启被控端才能回来」。P0 现场就是一次 RTT 尖峰越过 9s，Sweep 把设备连同
// 配对码一起删掉，主控端拿到的却是「配对码无效」—— 看起来像用户输错了码。
// 客户端侧已经改成失败即重连重注册（native/common/src/signaling/link_supervisor.cpp），
// 这一侧放宽窗口是为了让**别人**在抖动期间查到的仍是「设备在、连一下试试」，
// 而不是「没有设备认领这个码」。

func heartbeatTimeoutFromProtocol() time.Duration {
	return time.Duration(protocol.SignalingHeartbeatTimeoutMs) * time.Millisecond
}

// touchLocked 刷新 LastSeen。调用方必须持锁。
func (r *registry) touchLocked(id DeviceID, now time.Time) error {
	state, ok := r.devices[id]
	if !ok {
		return newError(protocol.ErrorDeviceOffline, "设备 %s 未注册或已被心跳清理", id)
	}
	state.device.LastSeen = now
	return nil
}

// sweepLocked 清理超时设备（连同它的配对码），返回被清理的设备数与要发出去的 peer_lost。
// 调用方必须持锁；事件由调用方在解锁之后投递。
func (r *registry) sweepLocked(now time.Time) (int, []peerLoss) {
	removed := 0
	var losses []peerLoss
	for id, state := range r.devices {
		if now.Sub(state.device.LastSeen) > r.opts.HeartbeatTimeout {
			delete(r.devices, id)
			if state.code != "" {
				delete(r.codes, state.code)
			}
			// 连接级对端也要摘掉：设备被判离线后，往它的连接转推候选没有意义，
			// 还会把一条已经失活的连接永久留在会话里。
			//
			// 摘的是**这条设备名下所有连接**，不只是 state.peerID：那个字段只记"最后一条
			// 注册的"，而同一台设备可以既注册过、又作为对端挂在别人的会话里（主控端设备
			// 也有身份）。判据是 Peer.Device，所以两张表都要看：连接表 r.peers 与会话表
			// session.peers —— 旧实现只扫了前者、还只删 peers 不删 punch，于是被清掉的
			// 连接把自己的 UDP 映射留在了会话里（COL-248 review #1）。
			doomed := make(map[string]struct{})
			if state.peerID != "" {
				doomed[state.peerID] = struct{}{}
			}
			for peerID, peer := range r.peers {
				if peer.Device == id {
					doomed[peerID] = struct{}{}
				}
			}
			for _, session := range r.sessions {
				for peerID, peer := range session.peers {
					if peer.Device == id {
						doomed[peerID] = struct{}{}
					}
				}
			}
			for peerID := range doomed {
				delete(r.peers, peerID)
				// 连接级清理走**同一个**函数（peers + punch 条目 + 两位状态），
				// 不在这里再手写一遍。
				losses = append(losses, r.dropPeerFromSessionsLocked(peerID)...)
			}
			for sid, session := range r.sessions {
				if session.device == id {
					delete(r.sessions, sid)
				}
			}
			removed++
		}
	}

	// 会话回收：没有任何连接挂着的会话在 SessionTTL 之后删除。
	// 不立即删是为了让同一 session_id 的重连沿用 relayGen 单调序列（见 sessionState.updated）。
	for sid, session := range r.sessions {
		if len(session.peers) == 0 && now.Sub(session.updated) > r.opts.SessionTTL {
			delete(r.sessions, sid)
		}
	}

	// 配对码不再过期（rev 19：码只由用户设、长期有效），所以这里只剩"设备没了就删码"。
	// 悬空索引的清理放在 deviceForCodeLocked 里做，两处都写会变成两套判据。
	return removed, losses
}
