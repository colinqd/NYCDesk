package registry

import (
	"bytes"
	"context"
	"time"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/relaytoken"
)

// Peer 是一条**已连上服务器**的客户端连接的输出端（W1.6）。
//
// 为什么放在 registry 而不是 app：
//   - 「候选要转推给同一 session 的对端」是**会话语义**，不是传输细节；
//   - registry 仍然不做 IO：Deliver 是 app 注入的回调，单测里换成内存切片即可断言
//     「候选确实到达对端」，不需要真的开 socket；
//   - ID 由 app 生成（连接级唯一）。Device 在 register 成功后回填，未注册的连接为空。
//
// 锁内只做 map 操作：Deliver **一律在解锁之后**调用，避免一条慢连接阻塞整个 registry。
type Peer struct {
	ID      string
	Device  DeviceID
	Deliver func(protocol.MsgID, any) error
}

// ConnectRequest 是 connect(103) 的领域入参（W1.6 版）。
//
// 与旧签名相比多了三件事：
//  1. Requester：发起连接的**这条连接**（用于后续候选/中继的定向转推）；
//  2. RequesterPubKey：connect 里声明的请求方公钥（可空）；
//  3. 公钥非空时做 TOFU 校验——必须能绑定到请求方**已注册**的身份，且与注册值一致。
type ConnectRequest struct {
	SessionID       SessionID
	Target          DeviceID
	RemoteAddr      string
	Requester       Peer
	RequesterPubKey []byte
}

// Stats 给健康检查用的只读快照。
type Stats struct {
	Devices  int
	Sessions int
}

// AttachPeer 绑定一条连接的输出端；注册设备后由 app 调用。
//
// 同时把该连接加入「已经指向这台设备」的会话——常见顺序是
// host 先 register（此时还没有会话），观众 connect 时才建会话，所以
// ConnectWithPeer 会主动从 r.peers 里取目标设备的连接，而不依赖调用顺序。
func (r *registry) AttachPeer(ctx context.Context, peer Peer) error {
	if err := ctxError(ctx); err != nil {
		return err
	}
	if peer.ID == "" {
		return newError(protocol.ErrorInternal, "peer.ID 不能为空")
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}

	r.peers[peer.ID] = peer
	if peer.Device != "" {
		if state, ok := r.devices[peer.Device]; ok {
			state.peerID = peer.ID
		}
	}
	for _, session := range r.sessions {
		if peer.Device != "" && session.device == peer.Device {
			if session.peers == nil {
				session.peers = make(map[string]Peer)
			}
			session.peers[peer.ID] = peer
		}
	}
	return nil
}

// DetachPeer 连接结束时清理（幂等）。不删设备本身：设备由 heartbeat/Sweep 决定去留。
func (r *registry) DetachPeer(ctx context.Context, peerID string) {
	if peerID == "" {
		return
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	delete(r.peers, peerID)
	for _, session := range r.sessions {
		delete(session.peers, peerID)
		// 打洞端点只在"这条连接"有效：连接没了，它记的 NAT 映射也随时可能被回收，
		// 留着会让重连的那一端拿到一个必然打不通的旧端口（表现为 3 秒超时而不是新打洞）。
		delete(session.punch, peerID)
	}
	for _, state := range r.devices {
		if state.peerID == peerID {
			state.peerID = ""
		}
	}
}

// ConnectWithPeer 建立/绑定会话，并把请求方与目标设备（如在线）加入会话的对端集合。
func (r *registry) ConnectWithPeer(ctx context.Context, req ConnectRequest) error {
	if err := ctxError(ctx); err != nil {
		return err
	}
	if req.SessionID == "" {
		return newError(protocol.ErrorInternal, "session_id 不能为空")
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}

	state, ok := r.devices[req.Target]
	if !ok {
		return newError(protocol.ErrorDeviceOffline, "设备 %s 未注册或已被心跳清理", req.Target)
	}

	// TOFU：声明了公钥就必须能绑定到请求方身份，且与注册时的一致。
	// 两个分支都必须拒绝而不是"降级放行"——静默接受等于把身份绑定变成装饰。
	if len(req.RequesterPubKey) > 0 {
		if req.Requester.Device == "" {
			return newError(protocol.ErrorAuthFailed, "connect 携带 pub_key 但请求方未注册：无法绑定身份")
		}
		requesterState, exists := r.devices[req.Requester.Device]
		if !exists {
			return newError(protocol.ErrorDeviceOffline, "请求方设备 %s 未注册", req.Requester.Device)
		}
		if len(requesterState.device.PubKey) == 0 ||
			!bytes.Equal(requesterState.device.PubKey, req.RequesterPubKey) {
			// 错误码是 IDENTITY_CHANGED（schema_rev 9 起的一等错误码），不是 AUTH_FAILED：
			// 这两件事的处置正好相反 —— 凭据错可以重试，身份变了只能重新配对。
			// 行为按设计稿 §4：**拒绝**，不静默重置 —— 静默重置等于给攻击者一条
			// 「先触发不匹配清空信任、再以自己的公钥注册」的路。
			// 文案里同时保留 IDENTITY_CHANGED 字样：日志与老客户端的 grep 都认这个词。
			// 注意这条只覆盖"同一条连接内 register 与 connect 自洽"；跨会话的判定在
			// Register 的持久 TOFU 里（identity.go），记录过期之后仍以那份为准。
			r.logf("event=identity_rejected device=%s reason=connect_pubkey_mismatch fingerprint=%s",
				req.Requester.Device, identity.Fingerprint(req.RequesterPubKey))
			return newError(protocol.ErrorIdentityChanged,
				"请求方公钥与注册值不一致（IDENTITY_CHANGED：设备身份已变更，需重新配对）")
		}
	}

	session, exists := r.sessions[req.SessionID]
	if exists {
		if session.device != req.Target {
			return newError(protocol.ErrorBusy, "会话 %s 已绑定到设备 %s", req.SessionID, session.device)
		}
	} else {
		session = &sessionState{
			device:  req.Target,
			created: r.opts.Now(),
			peers:   make(map[string]Peer),
		}
		r.sessions[req.SessionID] = session
	}
	if session.peers == nil {
		session.peers = make(map[string]Peer)
	}

	// 目标设备的连接（如果已经 register 并 AttachPeer）也必须在会话里，
	// 否则观众上报的候选只能回执、永远到不了被控端。
	if targetState, targetOK := r.devices[req.Target]; targetOK {
		if targetPeer, peerOK := r.peers[targetState.peerID]; peerOK {
			session.peers[targetPeer.ID] = targetPeer
		}
	}
	if req.Requester.ID != "" {
		session.peers[req.Requester.ID] = req.Requester
	}

	if req.RemoteAddr != "" {
		state.device.Addr = req.RemoteAddr
	}
	return nil
}

// ExchangeCandidateFrom 记录候选并把**同会话的其他连接**作为转推目标返回（解锁后送达）。
//
// fromPeerID 为空表示"没有来源"（旧的 registry 级调用）：此时只落库不转推。
// 重复候选仍然幂等，且**不重复转推**——否则两端互相回显会形成放大环。
func (r *registry) ExchangeCandidateFrom(ctx context.Context, sid SessionID, fromPeerID string, c Candidate) error {
	if err := ctxError(ctx); err != nil {
		return err
	}
	if c.Addr == "" || c.Port == 0 {
		return newError(protocol.ErrorNetworkUnreachable, "候选不完整：addr=%q port=%d", c.Addr, c.Port)
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}
	session, ok := r.sessions[sid]
	if !ok {
		r.mu.Unlock()
		return newError(protocol.ErrorDeviceOffline, "会话 %s 不存在", sid)
	}
	for _, existing := range session.candidates {
		if existing.Addr == c.Addr && existing.Port == c.Port && existing.Proto == c.Proto {
			r.mu.Unlock()
			return nil // 幂等：重复上报不算错，也不再转推
		}
	}
	session.candidates = append(session.candidates, c)
	targets := peerTargetsLocked(session, fromPeerID)
	r.mu.Unlock()

	if len(targets) == 0 {
		return nil
	}
	payload := protocol.SignalingCandidate{
		SessionID: string(sid),
		Addr:      c.Addr,
		Port:      c.Port,
		Proto:     c.Proto,
		Kind:      c.Kind,
		Priority:  c.Priority,
	}
	deliverAll(targets, protocol.MsgSignalingCandidate, payload)
	return nil
}

// RelayTo 按角色给会话内每一端签发中继票并推送（W2.3）。
//
// 一次签**多张**票（每端一张，见 RelayGrant 的注释）：票据一次性，共用就等于只有
// 先连的那端能进。角色取自连接身份而不是客户端自报：连接上的 Device 与会话目标设备
// 相同才是 host —— 让客户端自报角色等于让它自选"我占 host 位"，能把真被控端挤掉。
//
// 锁纪律：在锁内只取对端快照与会话设备，HMAC 与 Deliver 都在解锁之后做。
// 前者是 CPU（不该占着全局锁），后者会写 socket（一条慢连接不能拖住整个 registry）。
func (r *registry) RelayTo(ctx context.Context, sid SessionID, requester Peer) (RelayGrant, error) {
	if err := ctxError(ctx); err != nil {
		return RelayGrant{}, err
	}
	if r.relayIssuer == nil {
		// 明确说"本服务器不提供中继"，而不是发一张占位票让客户端自己发现连不上。
		return RelayGrant{}, newError(protocol.ErrorRelayRequired,
			"本服务器未启用中继（--relay-addr / --relay-port 未配置）：请使用直连候选地址")
	}

	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return RelayGrant{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	session, ok := r.sessions[sid]
	if !ok {
		r.mu.Unlock()
		return RelayGrant{}, newError(protocol.ErrorDeviceOffline, "会话 %s 不存在", sid)
	}
	hostDevice := session.device
	// 同一会话可以**反复申请**（断链后重新授权就走这条路）：每次申请把代数 +1，
	// 两端各拿到新票，旧票代数落后、中继会拒。这里刻意不加"只许申请一次"的门槛——
	// 那会把一次 30 秒的信号空档变成会话永久终结。
	session.relayGen++
	generation := session.relayGen
	targets := peerTargetsLocked(session, "")
	if requester.ID != "" {
		targets = appendUniquePeer(targets, requester)
	}
	r.mu.Unlock()

	grants := make([]RelayGrant, 0, len(targets))
	var requesterGrant RelayGrant
	viewerDevice := ""
	for _, target := range targets {
		role := relaytoken.RoleViewer
		if target.Device != "" && target.Device == hostDevice {
			role = relaytoken.RoleHost
		} else if viewerDevice == "" {
			viewerDevice = string(target.Device)
		}
		token, claims, err := r.relayIssuer.Issue(relaytoken.Claims{
			SessionID:    string(sid),
			HostDevice:   string(hostDevice),
			ViewerDevice: viewerDevice,
			Role:         role,
			Generation:   generation,
		})
		if err != nil {
			return RelayGrant{}, newError(protocol.ErrorInternal, "中继令牌签发失败：%v", err)
		}
		grant := RelayGrant{
			Addr:       r.opts.Relay.Addr,
			Port:       r.opts.Relay.Port,
			Token:      token,
			ExpiresAt:  time.UnixMilli(claims.ExpiresAtMs),
			Role:       role,
			Generation: claims.Generation,
		}
		grants = append(grants, grant)
		if target.ID == requester.ID {
			requesterGrant = grant
		}
		if target.Deliver != nil {
			// 单条连接写失败只影响它自己：票已经签好，其他端仍然收到。
			_ = target.Deliver(protocol.MsgSignalingRelay, protocol.SignalingRelay{
				SessionID:   string(sid),
				Addr:        grant.Addr,
				Port:        grant.Port,
				Token:       grant.Token,
				ExpiresAtMs: millis(grant.ExpiresAt),
			})
		}
	}
	// 兼容壳 Relay（无连接身份）没有可推送的对端：仍然给它签一张 viewer 票，
	// 否则「会话存在但没人入会」这条老路径会变成"授权为空"，让调用方以为中继没配。
	if len(grants) == 0 {
		token, claims, err := r.relayIssuer.Issue(relaytoken.Claims{
			SessionID:    string(sid),
			HostDevice:   string(hostDevice),
			ViewerDevice: string(requester.Device),
			Role:         relaytoken.RoleViewer,
			Generation:   generation,
		})
		if err != nil {
			return RelayGrant{}, newError(protocol.ErrorInternal, "中继令牌签发失败：%v", err)
		}
		requesterGrant = RelayGrant{
			Addr:       r.opts.Relay.Addr,
			Port:       r.opts.Relay.Port,
			Token:      token,
			ExpiresAt:  time.UnixMilli(claims.ExpiresAtMs),
			Role:       relaytoken.RoleViewer,
			Generation: claims.Generation,
		}
	}
	if requesterGrant.Token == "" && len(grants) > 0 {
		requesterGrant = grants[0]
	}

	// 会话上留一份（观测量：/healthz 与排障看得到"这个会话最近一次授权的角色与有效期"）。
	r.mu.Lock()
	if live, ok := r.sessions[sid]; ok {
		live.grant = requesterGrant
	}
	r.mu.Unlock()
	return requesterGrant, nil
}

// Stats 返回设备与会话数量（健康检查只读）。
func (r *registry) Stats() Stats {
	r.mu.Lock()
	defer r.mu.Unlock()
	return Stats{Devices: len(r.devices), Sessions: len(r.sessions)}
}

// peerTargetsLocked 取会话内除 fromPeerID 外的连接。调用方必须持锁。
func peerTargetsLocked(session *sessionState, fromPeerID string) []Peer {
	targets := make([]Peer, 0, len(session.peers))
	for id, peer := range session.peers {
		if fromPeerID != "" && id == fromPeerID {
			continue
		}
		targets = append(targets, peer)
	}
	return targets
}

func appendUniquePeer(peers []Peer, peer Peer) []Peer {
	for _, existing := range peers {
		if existing.ID == peer.ID {
			return peers
		}
	}
	return append(peers, peer)
}

// deliverAll 在解锁之后调用。单条连接写失败只影响它自己：
// 候选/授权已经落库，其他对端仍然收到。
func deliverAll(peers []Peer, id protocol.MsgID, body any) {
	for _, peer := range peers {
		if peer.Deliver == nil {
			continue
		}
		_ = peer.Deliver(id, body)
	}
}

func millis(moment time.Time) uint64 {
	if moment.IsZero() {
		return 0
	}
	ms := moment.UnixMilli()
	if ms < 0 {
		return 0
	}
	return uint64(ms)
}
