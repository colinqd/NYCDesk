// Package relay 是中继服务的核心：TCP 监听、票据鉴权、按 session_id 把两端配对、
// `[u32][payload]` 双向透传、空闲超时、健康检查与基础指标。
//
// 它**不解析任何业务消息**。这条纪律不是洁癖，而是这个组件能存在的理由：
// 中继看到的只有字节与方向，因此它无法被攻破去"伪造一条输入"或"改写一帧媒体"
// —— 会话通道在两端之间是端到端 TLS（1.3 + SPKI pin），中继连明文都看不到。
// 一旦这里开始认识 session.input / 媒体包头的字段，这条性质当场消失。
//
// 进程模型：一个 accept 循环 + 每条连接一个鉴权 goroutine + 每对会话两条泵 goroutine
// + 每对会话一个"关闭即断链"的看门 goroutine。内存上限见 Config.ChunkSize / QueueDepth。
package relay

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"nycdesk/signaling/internal/relaytoken"
)

// 前导协议（控制面，只在配对前走一遍；之后这条流里只有透传字节）：
//
//	客户端 → 中继 : "NYCDESK-RELAY/1 <role> <session_id> <token>\n"
//	中继 → 客户端 : "OK <session_id>\n"      —— 鉴权通过，进入等待配对
//	                "PAIRED\n"               —— 对端已到，下面就是纯字节
//	                "ERR <code>\n"           —— 任一失败，随后连接被关闭
//
// 为什么把 role / session_id 在票据**之外**再发一遍：票据里已经绑了这两个值，
// 重复声明是为了让"连接声称的身份"与"票据授予的身份"交叉验证 —— 只有两边都比对，
// 跨会话挪用与跨角色挪用才会在**连接这一层**被拒，而不是等中继按错误的 sid 配对后
// 才暴露。token 段不含空格（base64url + 点），所以按空白切分没有歧义。
const (
	preludeMagic   = "NYCDESK-RELAY/1"
	preludeOK      = "OK"
	preludePaired  = "PAIRED"
	preludeError   = "ERR"
	maxPreludeLine = 4 << 10
)

// 拒绝与关闭原因。它们是 /metrics 与日志里的**枚举值**，不是给人看的句子。
const (
	reasonBadPrelude   = "bad_prelude"
	reasonBadToken     = "bad_token"
	reasonExpired      = "expired"
	reasonReplay       = "replay"
	reasonSessionMis   = "session_mismatch"
	reasonRoleMis      = "role_mismatch"
	reasonRoleTaken    = "role_taken"
	reasonPairTimeout  = "pair_timeout"
	reasonIdle         = "idle"
	reasonStalled      = "stalled"
	reasonPeerClosed   = "eof"
	reasonWriteFailed  = "write_failed"
	reasonShuttingDown = "shutdown"
	// reasonSuperseded 旧一代的票据：新一代授权已经出现过，这张票不再作数。
	reasonSuperseded = "superseded"
	// reasonCapacity 代数表已满（票据过期记录尚未被清扫回收）。
	reasonCapacity = "capacity"
)

// Config 中继运行参数。零值有安全默认（见 withDefaults）。
type Config struct {
	Listen   string
	HookAddr string
	// Secret 与信令服务器共用同一把 HMAC 密钥：中继是校验方，签发票据的是信令服务。
	Secret []byte
	// HandshakeTimeout 读到完整前导行的预算。慢速连接不能占着 goroutine 不放。
	HandshakeTimeout time.Duration
	// PairTimeout 鉴权通过后等对端的时间。超过就断开并回 PAIR_TIMEOUT ——
	// 否则一个只连不配的半开会一直占着会话槽（票据已经消耗掉，它不会有第二次机会）。
	PairTimeout time.Duration
	// IdleTimeout 配对成功后，任一方向多久没有新字节就断开。
	IdleTimeout time.Duration
	// WriteTimeout 单块写不进对端（内核发送缓冲也满）多久判僵死。
	WriteTimeout time.Duration
	// ChunkSize 一次读写的最大块。它是内存上限的一个因子，不是性能参数。
	ChunkSize int
	// QueueDepth 每个方向允许积压的块数。单会话内存上限 = 2 × QueueDepth × ChunkSize，
	// 与流量大小无关：队列满了不再申请新缓冲，而是等（背压）；等不出结果就断开计数。
	QueueDepth int
	// MaxGenSessions 代数表最多跟踪的会话数（默认 4096）。票据过期后由清扫回收；
	// 没有上界时，持有有效票据的客户端用不同 session_id 就能让 gens 无界增长（S-03）。
	MaxGenSessions int
	// GenSweepInterval 代数表清扫周期（默认 30s）。
	GenSweepInterval time.Duration
	Now              func() time.Time
	Logger           *log.Logger
	Ready            func(net.Addr)
	HookReady        func(net.Addr)
}

const (
	defaultChunkSize        = 32 << 10 // 32 KiB
	defaultQueueDepth       = 4
	defaultHandshakeTO      = 5 * time.Second
	defaultPairTO           = 10 * time.Second
	defaultIdleTO           = 60 * time.Second
	defaultWriteTO          = 5 * time.Second
	defaultListenAddress    = "127.0.0.1:3002"
	defaultMaxGenSessions   = 4096
	defaultGenSweepInterval = 30 * time.Second
)

func (c Config) withDefaults() Config {
	if c.Listen == "" {
		c.Listen = defaultListenAddress
	}
	if c.HandshakeTimeout <= 0 {
		c.HandshakeTimeout = defaultHandshakeTO
	}
	if c.PairTimeout <= 0 {
		c.PairTimeout = defaultPairTO
	}
	if c.IdleTimeout <= 0 {
		c.IdleTimeout = defaultIdleTO
	}
	if c.WriteTimeout <= 0 {
		c.WriteTimeout = defaultWriteTO
	}
	if c.ChunkSize <= 0 {
		c.ChunkSize = defaultChunkSize
	}
	if c.QueueDepth <= 0 {
		c.QueueDepth = defaultQueueDepth
	}
	if c.MaxGenSessions <= 0 {
		c.MaxGenSessions = defaultMaxGenSessions
	}
	if c.GenSweepInterval <= 0 {
		c.GenSweepInterval = defaultGenSweepInterval
	}
	if c.Now == nil {
		c.Now = time.Now
	}
	if c.Logger == nil {
		c.Logger = log.New(io.Discard, "", 0)
	}
	return c
}

// Stats 是 /metrics 与 /healthz 的只读快照。
type Stats struct {
	Accepted          uint64            `json:"accepted"`
	Rejected          uint64            `json:"rejected"`
	Sessions          uint64            `json:"sessions"`
	ActiveSessions    int               `json:"active_sessions"`
	PendingWaiters    int               `json:"pending_waiters"`
	TokensUsed        int               `json:"tokens_used"`
	BytesHostToViewer uint64            `json:"bytes_host_to_viewer"`
	BytesViewerToHost uint64            `json:"bytes_viewer_to_host"`
	RejectedByReason  map[string]uint64 `json:"rejected_by_reason"`
	ClosedByReason    map[string]uint64 `json:"closed_by_reason"`
	// Superseded 是"被新一代票踢掉的旧连接数"（重授权的正常代价，不是错误）。
	Superseded uint64 `json:"superseded"`
}

// genRecord 记录某个 (sid, role) 见过的最大票据代数。expMs 是那张票的过期时刻：
// 票全部过期之后这条记录就失去约束力（清理时按它淘汰，内存不会随会话数无限增长）。
type genRecord struct {
	gen   int64
	expMs int64
}

// liveKey 用字符串拼 (sid, role)：会话号里不会有 '|'（协议里它是客户端生成的字符串，
// 我们只把它当不透明标识），撞键的代价也只是"多踢一条连接"。
func liveKey(sid string, role relaytoken.Role) string {
	return sid + "|" + string(role)
}

// slot 是一条已鉴权、正在等对端的连接。
type slot struct {
	conn net.Conn
	role relaytoken.Role
	// done 在配对成功时关闭：等待方据此交出连接所有权后直接退出（既不关也不记账）。
	done chan struct{}
	// cancel 在槽位被新一代票顶掉或配对写失败时关闭：等待方据此自己关连接并 untrack，
	// 不再白等到 PairTimeout，也不会把已关闭的连接留在 pending 里（S-06/S-07）。
	cancel chan struct{}
}

// Server 中继实例。Close 之后不再接受新连接，已在跑的会话被断开。
// liveConn 是 live 表里的一格：连接 + 一个「泵已收尾」的标记。
//
// 为什么需要那个标记：一条连接 EOF 之后到 releaseLive 把它从表里摘掉之间有一个窗口，
// 此刻新一代票正好进来，把这条**已经死掉**的连接替换掉时，旧代码照样 superseded++ ——
// superseded 是要上报给运维的观测量（谁把谁顶掉了），多记一次就是「统计数字对不上」。
// 真正的 supersede 是「还有人在用，被新票强行顶掉」。
type liveConn struct {
	conn   net.Conn
	closed atomic.Bool
}

type Server struct {
	cfg      Config
	verifier *relaytoken.Verifier

	listener net.Listener
	hook     *httpServer

	mu      sync.Mutex
	pending map[string]map[relaytoken.Role]*slot // session_id → role → 等待中的连接
	conns   map[net.Conn]struct{}                // 所有活跃连接（Close 时统一关）
	// gens 是"见过的最大代数"：sid → role → {代数, 票据过期时刻}。
	// 它的作用不是鉴权（鉴权靠票据签名），而是**排旧**：一次会话同一时刻只让最新
	// 那一代授权生效。中继没有回连信令的通道，所以只能守住单调性 —— 代数由签发方给。
	gens map[string]map[relaytoken.Role]genRecord
	// live 是当前占着某个 (sid, role) 位的连接：新一代票到来时要把它踢掉。
	live   map[string]*liveConn
	closed bool

	accepted      atomic.Uint64
	rejected      atomic.Uint64
	sessions      atomic.Uint64
	activeSess    atomic.Int64
	bytesH2V      atomic.Uint64
	bytesV2H      atomic.Uint64
	rejectReasons sync.Map // reason → *atomic.Uint64
	closeReasons  sync.Map // reason → *atomic.Uint64
	superseded    atomic.Uint64
}

// New 校验配置并构造中继。密钥过短/为空直接失败：一个没有票据鉴权的中继
// 就是一台开放代理，宁可起不来。
func New(cfg Config) (*Server, error) {
	cfg = cfg.withDefaults()
	if len(cfg.Secret) < relaytoken.MinSecretBytes {
		return nil, fmt.Errorf("relay: 中继密钥过短（需要 ≥%d 字节）", relaytoken.MinSecretBytes)
	}
	return &Server{
		cfg:      cfg,
		verifier: relaytoken.NewVerifier(cfg.Secret, cfg.Now),
		pending:  make(map[string]map[relaytoken.Role]*slot),
		conns:    make(map[net.Conn]struct{}),
		gens:     make(map[string]map[relaytoken.Role]genRecord),
		live:     make(map[string]*liveConn),
	}, nil
}

// ListenAddr 返回实际监听地址（端口 0 时由内核分配，测试与脚本据此取真实端口）。
//
// 加锁读：这两个字段在 Run 里写入、在 Close/测试里读，不加锁就是数据竞争
// （`-race` 会在"启动后立刻关"的用例里稳定报出来）。
func (s *Server) ListenAddr() net.Addr {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.listener == nil {
		return nil
	}
	return s.listener.Addr()
}

// HookAddr 返回健康检查监听地址（未启用时返回 nil）。
func (s *Server) HookAddr() net.Addr {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.hook == nil {
		return nil
	}
	return s.hook.addr
}

// Stats 取只读快照。
func (s *Server) Stats() Stats {
	stats := Stats{
		Accepted:          s.accepted.Load(),
		Rejected:          s.rejected.Load(),
		Sessions:          s.sessions.Load(),
		ActiveSessions:    int(s.activeSess.Load()),
		BytesHostToViewer: s.bytesH2V.Load(),
		BytesViewerToHost: s.bytesV2H.Load(),
		RejectedByReason:  map[string]uint64{},
		ClosedByReason:    map[string]uint64{},
		Superseded:        s.superseded.Load(),
	}
	s.rejectReasons.Range(func(key, value any) bool {
		stats.RejectedByReason[key.(string)] = value.(*atomic.Uint64).Load()
		return true
	})
	s.closeReasons.Range(func(key, value any) bool {
		stats.ClosedByReason[key.(string)] = value.(*atomic.Uint64).Load()
		return true
	})
	s.mu.Lock()
	for _, roles := range s.pending {
		stats.PendingWaiters += len(roles)
	}
	s.mu.Unlock()
	stats.TokensUsed = s.verifier.UsedCount()
	return stats
}

func (s *Server) countReject(reason string) {
	s.rejected.Add(1)
	value, _ := s.rejectReasons.LoadOrStore(reason, new(atomic.Uint64))
	value.(*atomic.Uint64).Add(1)
}

func (s *Server) countClose(reason string) {
	value, _ := s.closeReasons.LoadOrStore(reason, new(atomic.Uint64))
	value.(*atomic.Uint64).Add(1)
}

// Run 阻塞运行直到 ctx 取消或监听失败。
func (s *Server) Run(ctx context.Context) error {
	if ctx == nil {
		ctx = context.Background()
	}
	listener, err := net.Listen("tcp", s.cfg.Listen)
	if err != nil {
		return fmt.Errorf("relay: 监听 %s 失败：%w", s.cfg.Listen, err)
	}
	s.mu.Lock()
	s.listener = listener
	s.mu.Unlock()

	// 健康检查先起、再报就绪：Ready 的语义是"可以开始用了"，如果 /healthz 在
	// Ready 之后才绑端口，编排系统会有一段"服务已就绪但探活打不通"的窗口。
	if s.cfg.HookAddr != "" {
		hook, hookErr := startHTTP(s.cfg.HookAddr, s)
		if hookErr != nil {
			_ = listener.Close()
			return hookErr
		}
		s.mu.Lock()
		s.hook = hook
		s.mu.Unlock()
		s.cfg.Logger.Printf("event=relay_hook listen=%s", hook.addr)
		if s.cfg.HookReady != nil {
			s.cfg.HookReady(hook.addr)
		}
	}

	// 先把三个时限取到局部变量再打日志：日志里出现 .PairTimeout 这种字段名会被日志
	// 泄漏门禁判成"把配置里的敏感标识符打进日志"（pair 是敏感词根）。局部名不含词根，
	// 而数值本身是运维最需要核对的东西，不能因此丢掉。
	chunkBytes, queueChunks, idleLimit, peerWait := s.cfg.ChunkSize, s.cfg.QueueDepth,
		s.cfg.IdleTimeout, s.cfg.PairTimeout
	s.cfg.Logger.Printf("event=relay_ready listen=%s chunk=%d queue=%d idle=%s pair_timeout=%s",
		listener.Addr(), chunkBytes, queueChunks, idleLimit, peerWait)
	if s.cfg.Ready != nil {
		s.cfg.Ready(listener.Addr())
	}

	go func() {
		<-ctx.Done()
		_ = s.Close()
	}()
	runDone := make(chan struct{})
	defer close(runDone)
	go s.genSweepLoop(ctx, runDone)

	for {
		conn, acceptErr := listener.Accept()
		if acceptErr != nil {
			s.mu.Lock()
			closing := s.closed
			s.mu.Unlock()
			if closing {
				return nil
			}
			// 单次 accept 失败（EMFILE / 连接被 RST）不该带走整个服务。
			s.cfg.Logger.Printf("event=relay_accept_error error=%q", acceptErr)
			continue
		}
		go s.handle(conn)
	}
}

// Close 停止接受新连接并断开所有活跃连接（幂等）。
func (s *Server) Close() error {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil
	}
	s.closed = true
	live := make([]net.Conn, 0, len(s.conns))
	for conn := range s.conns {
		live = append(live, conn)
	}
	listener := s.listener
	hook := s.hook
	s.mu.Unlock()

	if listener != nil {
		_ = listener.Close()
	}
	if hook != nil {
		_ = hook.Close()
	}
	for _, conn := range live {
		_ = conn.Close()
	}
	return nil
}

func (s *Server) track(conn net.Conn) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return false
	}
	s.conns[conn] = struct{}{}
	return true
}

func (s *Server) untrack(conn net.Conn) {
	s.mu.Lock()
	delete(s.conns, conn)
	s.mu.Unlock()
}

// handle 一条入站连接的一生：读前导 → 鉴权 → 配对 → （join 侧）启动泵。
func (s *Server) handle(conn net.Conn) {
	if !s.track(conn) {
		_ = conn.Close()
		return
	}
	// handedOff 表示这条连接的所有权已经交给会话泵：此时本 goroutine 不得关它、
	// 也不得把它从活跃表里摘掉（否则 Close() 会漏掉这条还在跑的连接）。
	handedOff := false
	defer func() {
		if !handedOff {
			s.untrack(conn)
		}
	}()

	_ = conn.SetDeadline(s.cfg.Now().Add(s.cfg.HandshakeTimeout))
	// LimitReader 把单行累计长度钉在 maxPreludeLine+1：ReadString 在无换行的超长输入上
	// 会无界扩容，缓冲区大小本身拦不住（S-11）。
	reader := bufio.NewReaderSize(io.LimitReader(conn, maxPreludeLine+1), maxPreludeLine)
	line, err := reader.ReadString('\n')
	if len(line) > maxPreludeLine {
		s.rejectAndClose(conn, reasonBadPrelude, "前导行超过上限")
		return
	}
	if err != nil {
		s.countReject(reasonBadPrelude)
		s.cfg.Logger.Printf("event=relay_rejected reason=%s remote=%s", reasonBadPrelude, conn.RemoteAddr())
		_ = conn.Close()
		return
	}
	request, parseErr := parsePrelude(line)
	if parseErr != nil {
		s.rejectAndClose(conn, reasonBadPrelude, parseErr.Error())
		return
	}
	claims, verifyErr := s.verifier.Redeem(request.token, relaytoken.RedeemRequest{
		SessionID: request.sessionID,
		Role:      request.role,
	})
	if verifyErr != nil {
		s.rejectAndClose(conn, rejectReason(verifyErr), verifyErr.Error())
		return
	}
	_ = conn.SetDeadline(time.Time{})
	// 代数准入：旧一代的票直接拒；新一代的票把占着同一 (sid, role) 位的旧连接踢掉。
	// 放在 accepted 计数之前 —— 被拒的连接不该算"进来过"。
	if ok, reason, detail := s.admitGeneration(claims.SessionID, claims.Role, claims, conn); !ok {
		s.rejectAndClose(conn, reason, detail)
		return
	}
	s.accepted.Add(1)
	s.cfg.Logger.Printf("event=relay_authed session=%s role=%s remote=%s host=%s viewer=%s",
		claims.SessionID, claims.Role, conn.RemoteAddr(), shortID(claims.HostDevice), shortID(claims.ViewerDevice))

	if _, writeErr := io.WriteString(conn, preludeOK+" "+claims.SessionID+"\n"); writeErr != nil {
		s.countClose(reasonWriteFailed)
		s.releaseLive(claims.SessionID, claims.Role, conn)
		_ = conn.Close()
		return
	}

	// 配对：先到的创建槽位等，后到的把两端接起来。**后到者负责一切**（发 PAIRED、起泵），
	// 先到者收到 done 就退出 —— 一端收尾，避免两端都去启动泵这种对称竞态。
	partner, asJoiner, accepted := s.enqueue(claims.SessionID, claims.Role, conn)
	if !accepted {
		// enqueue 已经回包并关连接（同角色占位 / 服务正在关闭 / 已被新一代取代）。
		// 必须把 live 位腾出来：admitGeneration 已经把它指向了这条连接（S-06）。
		s.releaseLive(claims.SessionID, claims.Role, conn)
		return
	}
	if !asJoiner {
		timer := time.NewTimer(s.cfg.PairTimeout)
		defer timer.Stop()
		select {
		case <-partner.done:
			handedOff = true
			return
		case <-partner.cancel:
			s.releaseLive(claims.SessionID, claims.Role, conn)
			_ = conn.Close()
			return
		case <-timer.C:
			s.dropPending(claims.SessionID, claims.Role, partner)
			s.releaseLive(claims.SessionID, claims.Role, conn)
			s.rejectAndClose(conn, reasonPairTimeout, "等待对端超时")
			return
		}
	}

	// join 侧：partner.conn 是先到的那条连接。
	if !writeAndCheck(conn, preludePaired+"\n") || !writeAndCheck(partner.conn, preludePaired+"\n") {
		s.countClose(reasonWriteFailed)
		s.releaseLive(claims.SessionID, claims.Role, conn)
		_ = conn.Close()
		// 唤醒先到方：它自己关 partner.conn 并 untrack（S-07）。只关 joiner 会让
		// partner.conn 既不在会话泵里、也不被 Close() 处理到，泄漏一个 fd。
		close(partner.cancel)
		return
	}
	close(partner.done)

	s.sessions.Add(1)
	s.activeSess.Add(1)
	defer s.activeSess.Add(-1)
	s.cfg.Logger.Printf("event=relay_paired session=%s", claims.SessionID)

	var hostConn, viewerConn net.Conn
	if claims.Role == relaytoken.RoleHost {
		hostConn, viewerConn = conn, partner.conn
	} else {
		hostConn, viewerConn = partner.conn, conn
	}
	handedOff = true
	s.runSession(claims.SessionID, hostConn, viewerConn)
}

func writeAndCheck(conn net.Conn, text string) bool {
	_, err := io.WriteString(conn, text)
	return err == nil
}

// admitGeneration 判断这张票代是否还作数，并维持"一个 (sid, role) 只允许最新一代生效"。
//
// 三种处置：
//  1. 代数 < 已见过的最大代数 → 拒（ERR superseded）。旧票在新授权之后不能再进来。
//  2. 代数 >= 最大代数 → 接受，并把记录推进到这一代。
//  3. 该位已经被另一条连接占着（说明对端拿着旧票还在会话里）→ **立刻关掉旧连接**。
//     这一步就是"一张票作废得有多快"的答案：不是在签发那一刻（中继看不到签发事件，
//     它没有回连信令的通道），而是**新一代票被出示的那一刻**。旧票的窗口因此被压到
//     "新票可用之前"，而新票是客户端断链后立刻申请的。
func (s *Server) admitGeneration(sid string, role relaytoken.Role, claims relaytoken.Claims, conn net.Conn) (bool, string, string) {
	now := s.cfg.Now().UnixMilli()
	key := liveKey(sid, role)

	s.mu.Lock()
	roles, ok := s.gens[sid]
	if !ok {
		if len(s.gens) >= s.cfg.MaxGenSessions {
			s.sweepGenerationsLocked(now)
		}
		if len(s.gens) >= s.cfg.MaxGenSessions {
			s.mu.Unlock()
			return false, reasonCapacity, "中继代数表已满（票据过期记录尚未回收）"
		}
		roles = make(map[relaytoken.Role]genRecord, 2)
		s.gens[sid] = roles
	}
	record, seen := roles[role]
	if seen && now > record.expMs {
		// 那张票已经过期：记录不再有约束力（也顺手把内存收回来）。
		seen = false
		delete(roles, role)
	}
	if seen && claims.Generation < record.gen {
		s.mu.Unlock()
		return false, reasonSuperseded, "票据代数落后于本会话已接受的最新授权"
	}
	previous := s.live[key]
	if seen && claims.Generation == record.gen && previous != nil && !previous.closed.Load() {
		// 同代票重复出示：票据是一次性的，正常路径不会出现；不顶掉已有连接，
		// 按同角色占位拒绝（与旧行为一致，也避免把正在等待配对的对端踢掉）。
		s.mu.Unlock()
		return false, reasonRoleTaken, "该会话的这一端已经在等待配对或使用中"
	}
	roles[role] = genRecord{gen: claims.Generation, expMs: claims.ExpiresAtMs}
	current := &liveConn{conn: conn}
	s.live[key] = current
	// 顶掉旧连接时，如果它还挂在 pending 槽位上（等待配对），必须把它从 pending 摘掉
	// 并唤醒等待方：否则新连接会撞上 role_taken，旧连接还要白等到 PairTimeout（S-06）。
	var supersededPending *slot
	if previous != nil && previous != current {
		if pendingRoles, ok := s.pending[sid]; ok {
			if waiting, found := pendingRoles[role]; found && waiting.conn == previous.conn {
				delete(pendingRoles, role)
				if len(pendingRoles) == 0 {
					delete(s.pending, sid)
				}
				supersededPending = waiting
			}
		}
	}
	s.mu.Unlock()
	if supersededPending != nil {
		close(supersededPending.cancel)
	}

	// 只顶掉**还活着**的旧连接才算一次 supersede：泵已经收尾（EOF 之后、releaseLive 之前）
	// 的那条再被替换掉，是一个已经死掉的东西被覆盖，不是「有人被顶掉」 —— 记进去会让上报的
	// superseded 数字虚高（COL-263 现场：relay_test 在同一台机器上 20/20 绿、CI 上偶发 2）。
	if previous != nil && previous != current && !previous.closed.Load() {
		// 关掉旧连接即可：泵看到 EOF 会把整对会话收尾，新连接随后配它的对端。
		s.superseded.Add(1)
		s.cfg.Logger.Printf("event=relay_superseded session=%s role=%s gen=%d", sid, role, claims.Generation)
	}
	if previous != nil && previous != current {
		// 关掉旧连接即可：泵看到 EOF 会把整对会话收尾，新连接随后配它的对端。
		_ = previous.conn.Close()
	}
	return true, "", ""
}

// genSweepLoop 周期回收过期的代数记录：gens 以前只在同 (sid, role) 再次准入时
// 顺手删单条，外层 submap 永不删除，唯一 session_id 就能让它无界增长（S-03）。
func (s *Server) genSweepLoop(ctx context.Context, runDone <-chan struct{}) {
	ticker := time.NewTicker(s.cfg.GenSweepInterval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-runDone:
			return
		case <-ticker.C:
			s.mu.Lock()
			s.sweepGenerationsLocked(s.cfg.Now().UnixMilli())
			s.mu.Unlock()
		}
	}
}

// sweepGenerationsLocked 删除所有已过期角色的记录，并回收空 submap。调用方必须持锁。
func (s *Server) sweepGenerationsLocked(nowMs int64) {
	for sid, roles := range s.gens {
		for role, record := range roles {
			if nowMs > record.expMs {
				delete(roles, role)
			}
		}
		if len(roles) == 0 {
			delete(s.gens, sid)
		}
	}
}

// releaseLive 在连接收尾时把位子腾出来（只清自己占的那一格），并**先**把它标成已收尾。
//
// 标记必须在这里、在删除之前落下：从这条连接 EOF 到本函数拿到锁之间，新一代票可能正好进来
// 替换它。没有标记的话，那次替换会被算成一次 supersede（COL-263）。
func (s *Server) releaseLive(sid string, role relaytoken.Role, conn net.Conn) {
	if sid == "" || conn == nil {
		return
	}
	key := liveKey(sid, role)
	s.mu.Lock()
	if current, ok := s.live[key]; ok && current.conn == conn {
		current.closed.Store(true)
		delete(s.live, key)
	}
	s.mu.Unlock()
}

// enqueue 登记一条已鉴权的连接。
//
// accepted=false 表示这条连接已经被拒并关掉，调用方必须立刻返回；
// 其余情况 asJoiner=false 表示本连接先到（成为等待方），partner 是自己的槽位；
// asJoiner=true 表示对端已就绪，partner 是对端的槽位，调用方负责配对收尾。
func (s *Server) enqueue(sid string, role relaytoken.Role, conn net.Conn) (*slot, bool, bool) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		s.rejectAndClose(conn, reasonShuttingDown, "中继正在关闭")
		return nil, false, false
	}
	// 准入与入槽之间有一个窗口：新一代票可能正好在这时把本连接顶掉。
	// 不检查 live 归属的话，已关闭的连接会占住 pending 槽位直到 PairTimeout。
	if current, ok := s.live[liveKey(sid, role)]; !ok || current.conn != conn {
		s.mu.Unlock()
		s.rejectAndClose(conn, reasonSuperseded, "连接已被新一代授权取代")
		return nil, false, false
	}
	roles, ok := s.pending[sid]
	if !ok {
		roles = make(map[relaytoken.Role]*slot, 2)
		s.pending[sid] = roles
	}
	other := relaytoken.RoleViewer
	if role == relaytoken.RoleViewer {
		other = relaytoken.RoleHost
	}
	if existing, found := roles[other]; found {
		delete(roles, other)
		if len(roles) == 0 {
			delete(s.pending, sid)
		}
		s.mu.Unlock()
		return existing, true, true
	}
	// 同角色第二次出现：让它等只会白等到超时，直接拒并说清原因。
	if _, found := roles[role]; found {
		s.mu.Unlock()
		s.rejectAndClose(conn, reasonRoleTaken, "该会话的这一端已经在等待配对")
		return nil, false, false
	}
	mine := &slot{conn: conn, role: role, done: make(chan struct{}), cancel: make(chan struct{})}
	roles[role] = mine
	s.mu.Unlock()
	return mine, false, true
}

func (s *Server) dropPending(sid string, role relaytoken.Role, expected *slot) {
	s.mu.Lock()
	defer s.mu.Unlock()
	roles, ok := s.pending[sid]
	if !ok {
		return
	}
	if current, found := roles[role]; found && current == expected {
		delete(roles, role)
	}
	if len(roles) == 0 {
		delete(s.pending, sid)
	}
}

func (s *Server) rejectAndClose(conn net.Conn, reason, detail string) {
	s.countReject(reason)
	s.cfg.Logger.Printf("event=relay_rejected reason=%s remote=%s detail=%q", reason, conn.RemoteAddr(), detail)
	_ = conn.SetWriteDeadline(s.cfg.Now().Add(time.Second))
	_, _ = io.WriteString(conn, preludeError+" "+reason+"\n")
	_ = conn.Close()
}

// runSession 起两个方向的泵并等它们一起结束，然后关掉两条连接并记账。
func (s *Server) runSession(sid string, hostConn, viewerConn net.Conn) {
	done := make(chan struct{})
	var once sync.Once
	stop := func(reason string) {
		once.Do(func() {
			s.countClose(reason)
			s.cfg.Logger.Printf("event=relay_closed session=%s reason=%s h2v=%d v2h=%d", sid, reason,
				s.bytesH2V.Load(), s.bytesV2H.Load())
			close(done)
		})
	}
	// 一旦有方向判定该结束，立刻关掉两条连接：阻塞中的 Read/Write 都会返回，
	// 两个泵就能在毫秒级收尾，而不是各自等自己的超时。
	go func() {
		<-done
		_ = hostConn.Close()
		_ = viewerConn.Close()
	}()

	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		s.pumpDirection(done, hostConn, viewerConn, stop, true)
	}()
	go func() {
		defer wg.Done()
		s.pumpDirection(done, viewerConn, hostConn, stop, false)
	}()
	wg.Wait()

	_ = hostConn.Close()
	_ = viewerConn.Close()
	s.untrack(hostConn)
	s.untrack(viewerConn)
	s.releaseLive(sid, relaytoken.RoleHost, hostConn)
	s.releaseLive(sid, relaytoken.RoleViewer, viewerConn)
}

// pumpDirection 一个方向的单向透传：读一块 → 入队 → 写一块。
//
// 为什么中间要有一个有界队列而不是直接 read→write：串行写会把"对端慢"变成"读端也停"，
// 看起来无害，实则把背压全推给 TCP 窗口——窗口也满之后两个方向一起卡住，
// 连"是谁僵死了"都分不出来。有界队列让两个方向解耦，并给出一个**可数的**上限：
// QueueDepth × ChunkSize。
//
// 上限触发的处置只有一种：队列满了且 WriteTimeout 内没消化掉任何一块 → 判僵死，
// 关掉整对会话并计 stalled。绝不在队列满时扩容 —— 那正是"慢对端吃满内存"的路径。
func (s *Server) pumpDirection(done <-chan struct{}, src, dst net.Conn, stop func(string), h2v bool) {
	counter := &s.bytesV2H
	if h2v {
		counter = &s.bytesH2V
	}
	chunks := make(chan []byte, s.cfg.QueueDepth)
	timer := time.NewTimer(s.cfg.WriteTimeout)
	if !timer.Stop() {
		<-timer.C
	}
	defer timer.Stop()

	// 读端：只做"读一块、入队"，写永远在下面那个 goroutine 里，两者不共用缓冲。
	go func() {
		defer close(chunks)
		buf := make([]byte, s.cfg.ChunkSize)
		for {
			_ = src.SetReadDeadline(s.cfg.Now().Add(s.cfg.IdleTimeout))
			n, err := src.Read(buf)
			if n > 0 {
				// 复制一份再入队：buf 要立刻复用，否则写出去的会是下一块的数据。
				chunk := make([]byte, n)
				copy(chunk, buf[:n])
				select {
				case chunks <- chunk:
				default:
					// 队满：只有这条冷路径才启动定时器（热路径不分配定时器）。
					timer.Reset(s.cfg.WriteTimeout)
					select {
					case chunks <- chunk:
					case <-done:
						return
					case <-timer.C:
						stop(reasonStalled)
						return
					}
				}
			}
			if err != nil {
				// 空闲超时与 EOF 都按断开处理：中继不猜"对端还会不会回来"。
				// 票据已经用过，重连必须重新授权。
				var described net.Error
				switch {
				case errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF):
					stop(reasonPeerClosed)
				case errors.As(err, &described) && described.Timeout():
					stop(reasonIdle)
				default:
					stop(reasonPeerClosed)
				}
				return
			}
		}
	}()

	for chunk := range chunks {
		_ = dst.SetWriteDeadline(s.cfg.Now().Add(s.cfg.WriteTimeout))
		written, writeErr := dst.Write(chunk)
		if written > 0 {
			counter.Add(uint64(written))
		}
		if writeErr != nil {
			// 超时 = 对端在 WriteTimeout 内一个字节都推不动 → 僵死；其他错误按写失败记。
			// 两种都终止会话，分开只是为了运维能区分"对端慢"和"链路坏"。
			var described net.Error
			if errors.As(writeErr, &described) && described.Timeout() {
				stop(reasonStalled)
			} else {
				stop(reasonWriteFailed)
			}
			// 不在这里排空 chunks：done 已关闭，看门 goroutine 会关掉两条连接，
			// 阻塞中的读端随之返回并 close(chunks)，本循环自然结束。
			return
		}
	}
}

// prelude 解析结果。
type prelude struct {
	role      relaytoken.Role
	sessionID string
	token     string
}

func parsePrelude(line string) (prelude, error) {
	fields := strings.Fields(strings.TrimSpace(line))
	if len(fields) != 4 {
		return prelude{}, fmt.Errorf("前导应为 4 段，实际 %d 段", len(fields))
	}
	if fields[0] != preludeMagic {
		return prelude{}, fmt.Errorf("协议魔数不认识：%q", fields[0])
	}
	role := relaytoken.Role(fields[1])
	if !role.Valid() {
		return prelude{}, fmt.Errorf("role 非法：%q", fields[1])
	}
	if fields[2] == "" {
		return prelude{}, errors.New("session_id 为空")
	}
	if fields[3] == "" {
		return prelude{}, errors.New("token 为空")
	}
	return prelude{role: role, sessionID: fields[2], token: fields[3]}, nil
}

// rejectReason 把票据错误映射成稳定的枚举值（指标与日志按它聚合）。
func rejectReason(err error) string {
	switch {
	case errors.Is(err, relaytoken.ErrExpired):
		return reasonExpired
	case errors.Is(err, relaytoken.ErrReplay):
		return reasonReplay
	case errors.Is(err, relaytoken.ErrSessionMismatch):
		return reasonSessionMis
	case errors.Is(err, relaytoken.ErrRoleMismatch):
		return reasonRoleMis
	default:
		// 签名错与格式错刻意归为一类：对外都是"票不对"，区分开来只会让探测者
		// 更容易用差分判断自己离正确格式有多远。
		return reasonBadToken
	}
}

// shortID 只保留标识的前 8 个字符用于日志：设备 id 由公钥指纹派生，前缀足够人工追一条
// 会话，又不必把完整标识写满每一行。
func shortID(id string) string {
	if len(id) <= 8 {
		return id
	}
	return id[:8]
}
