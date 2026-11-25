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
// 超时长度**来自协议生成物**：3s × 3 次 = 9s，不在这里写 9。

func heartbeatTimeoutFromProtocol() time.Duration {
	return time.Duration(protocol.HeartbeatMs) * time.Millisecond * time.Duration(protocol.HeartbeatMiss)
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

// sweepLocked 清理超时设备与过期配对码，返回被清理的设备数。调用方必须持锁。
func (r *registry) sweepLocked(now time.Time) int {
	removed := 0
	for id, state := range r.devices {
		if now.Sub(state.device.LastSeen) > r.opts.HeartbeatTimeout {
			delete(r.devices, id)
			if state.code != "" {
				delete(r.codes, state.code)
			}
			// 连接级对端也要摘掉：设备被判离线后，往它的连接转推候选没有意义，
			// 还会把一条已经失活的连接永久留在会话里。
			if state.peerID != "" {
				delete(r.peers, state.peerID)
				for _, session := range r.sessions {
					delete(session.peers, state.peerID)
				}
			}
			for sid, session := range r.sessions {
				if session.device == id {
					delete(r.sessions, sid)
				}
			}
			removed++
		}
	}

	// 设备还在但码已过期：删码即可（设备本身由心跳判定）。
	for code, deviceID := range r.codes {
		state, ok := r.devices[deviceID]
		if !ok || !now.Before(state.codeExpires) {
			delete(r.codes, code)
		}
	}
	return removed
}
