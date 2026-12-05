package registry

import (
	"context"

	"nycdesk/signaling/internal/protocol"
)

// PunchEndpoint 直接**别名**到协议生成物（与 Candidate 同一条理由：不与 schema 漂移）。
//
// 服务器对这五个字段一个都不解释：observed_* 是客户端从 punch_probe_reply(114) 里拿到的、
// 由**本服务器**算出来的值；ticket 由主控端生成。文件头说明为什么不能在这里"顺手校正"——
// 一校正就变成服务器参与打洞决策，而它拿不到任何能判对错的输入（UDP 映射不在 TCP 连接上）。
type PunchEndpoint = protocol.PunchEndpoint

// PunchResult 是一次 punch_offer(115) 的回执内容：服务器手上**现在的**对端 endpoint。
//
// Matched=false 只表示"对端还没 offer 过"，不表示出错：两端各自的 offer 时刻天然不对称
// （被控端常先注册、后收到会话），客户端应当继续等对面转推过来的 115。
type PunchResult struct {
	Matched bool
	Peer    PunchEndpoint
}

// SubmitPunch 记录本端打洞端点、把**同一条** offer 转给会话内其他连接，并回传对端端点。
//
// 与 ExchangeCandidateFrom 的两处刻意不同：
//  1. **不幂等**：重复提交等于重新打洞（新票据/新会话），必须覆盖并再次转推。
//     候选地址是静态事实所以能去重，打洞端点不是 —— 去重会让"断线后重打洞"永远用旧 ticket。
//  2. **supports=false 也照存照转**：不发或吞掉这条，对端只会死等一个不会来的 offer，
//     把"对方不支持"变成"超时"，而这正是任务书禁止的那类静默失败。
//
// 锁纪律与 peer.go 同：锁内只做 map 操作，Deliver 一律在解锁之后。
func (r *registry) SubmitPunch(ctx context.Context, sid SessionID, fromPeerID string, self PunchEndpoint) (PunchResult, error) {
	if err := ctxError(ctx); err != nil {
		return PunchResult{}, err
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return PunchResult{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	session, ok := r.sessions[sid]
	if !ok {
		r.mu.Unlock()
		return PunchResult{}, newError(protocol.ErrorDeviceOffline, "会话 %s 不存在", sid)
	}
	if session.punch == nil {
		session.punch = make(map[string]PunchEndpoint)
	}
	session.punch[fromPeerID] = self

	var result PunchResult
	for id, stored := range session.punch {
		if id == fromPeerID {
			continue
		}
		// 会话正常情况下只有两端；出现第三个连接时取"第一个非本端"而不是报错 ——
		// 报错会让一次多开的主控端把整条会话打死，而它未必是恶意的（重连瞬间可能并存两条）。
		result = PunchResult{Matched: true, Peer: stored}
		break
	}
	targets := peerTargetsLocked(session, fromPeerID)
	r.mu.Unlock()

	if len(targets) > 0 {
		deliverAll(targets, protocol.MsgSignalingPunchOffer, protocol.SignalingPunchOffer{
			SessionID: string(sid),
			Endpoint:  self,
		})
	}
	return result, nil
}
