// Package registry 是信令服务器的核心逻辑：注册 / 一次性配对码 / 候选交换 / 心跳清理 / 限流。
//
// 设计原则：
//   - **不碰网络**。所有方法接收 ctx + 值对象，返回 domain 类型或 *Error，因此可以脱离 socket 单测；
//   - **时间与随机数可注入**（Options.Now / Options.Rand），配对码过期与心跳超时才能确定性验证；
//   - **一个 Registry 一把大锁**。P0 的并发量级是「几百设备 / 几十会话」，用 map + RWMutex
//     比引入 shard/actor 更省心；锁内只做纯内存操作，不做 IO。
package registry

import (
	"context"
	"crypto/rand"
	"errors"
	"fmt"
	"io"
	"sync"
	"time"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/relaytoken"
	"nycdesk/signaling/internal/secure"
)

// DeviceID / SessionID / PairCode 是领域标识（不是协议消息字段，但取值格式受协议约束）。
type (
	DeviceID  string
	SessionID string
	PairCode  string
)

// Candidate 直接**别名**到协议生成物。
//
// 这里刻意不用 `type Candidate struct{...}` 再抄一份字段：那正是本项目最怕的
// 「第二份协议定义」。生成物里的 Candidate 字段（Addr/Port/Priority/Proto/Kind）
// 与设计文档完全一致，别名既满足签名又不可能漂移。
type Candidate = protocol.Candidate

// Display 同样别名到协议生成物：屏表是 schema_rev 6 的注册字段，
// 服务器只负责原样保存与回传，不解释坐标（解释是主控端与被控端的事）。
type Display = protocol.Display

// Device 一台已注册设备。
type Device struct {
	ID           DeviceID
	PubKey       []byte
	Candidates   []Candidate
	Capabilities []string
	Profile      string
	Displays     []Display
	Addr         string
	LastSeen     time.Time
	// SessionPin 是宿主会话通道证书的 SPKI pin（64 hex，schema_rev 15）。**由宿主自报**，
	// 服务器只做转发：它决定客户端的会话通道信任哪个身份。空 = 宿主没报（旧版本），
	// 客户端必须手填或拒绝明文——服务器绝不为它编一个值。
	SessionPin string
}

// RegisterRequest 注册入参。
type RegisterRequest struct {
	DeviceID     DeviceID
	PubKey       []byte
	Candidates   []Candidate
	Capabilities []string
	Profile      string
	Displays     []Display
	// SessionPin 同上：注册时带上来，lookup 原样回传。
	SessionPin string
	// PairCode 是宿主的**自设**配对码（schema_rev 17 引入，rev 19 起必填）。
	//
	// 服务器不再生成任何码：空值一律 PAIR_CODE_REQUIRED。码长期有效 ——
	// 不随 TTL 过期、不因一次 lookup 被消费，只有该设备换码或离线才失效。
	// 格式校验放在 Register 里（而不是让调用方各自判断），保证「什么算合法码」只有一处。
	PairCode PairCode
	// RemoteAddr 是**服务器观测到的**连接来源地址（与 LookupRequest.RemoteAddr 同口径），
	// 只用于注册限流。空值落在一个共享桶里，不豁免。
	RemoteAddr string
}

// RegisterReply 注册结果。
//
// 刻意**没有** PairCode：码是请求方自己设的，服务端再回一个只会让"这个码到底是谁的"
// 变成一道歧义题（rev 19 直接把字段从协议里删了）。也刻意没有 ExpiresAt：
// 配对码没有到期时间，wire 上那个 expires_at_ms 恒为 0。
type RegisterReply struct {
	DeviceID DeviceID
}

// LookupRequest 配对码查询入参。
type LookupRequest struct {
	Code PairCode
	// RemoteAddr 是**服务器观测到的**连接来源地址（app 层从 conn.RemoteAddr() 取），
	// 不是 wire 上的 lookup.requester_addr。后者是客户端自填字段，只作审计用途：
	// 拿它做限流键等于让客户端自己决定要不要被限（P0-1）。
	RemoteAddr string
}

// LookupReply 查询结果。无 ExpiresAt：配对码不过期（见 RegisterReply 的说明）。
type LookupReply struct {
	Device     Device
	Candidates []Candidate
}

// RelayGrant 是中继授权：两端各自拿到**只属于自己的**一张票（W2.3）。
//
// 为什么不能两端共用一张票：票据是一次性的（relaytoken.Verifier 记 nonce），
// 共用意味着先连上的一端把票用掉、另一端永远进不来。所以一次 RelayTo 会按角色
// 各签一张：host 票只能占 host 位，viewer 票只能占 viewer 位。
type RelayGrant struct {
	Addr      string
	Port      uint16
	Token     string
	ExpiresAt time.Time
	Role      relaytoken.Role
	// Generation 是本次授权在本会话内的代数（重新授权时递增）。中继按它判新旧：
	// 低代数的票在新一代出现过之后一律拒 —— 这是"一次会话同一时刻只有一张有效票"的落地方式。
	Generation int64
}

// RelayOptions 中继授权签发配置。
//
// Addr 为空 = 本服务器不提供中继：RelayTo 返回 RELAY_REQUIRED，客户端走直连候选。
// 这是"中继是可选能力"的唯一开关 —— 没有半开状态（Addr 有、Port 没、密钥没都算配置错，
// New 直接拒绝），因为半开的表现是"签出一张验不过的票"，比明确不启用更难查。
type RelayOptions struct {
	Addr   string
	Port   uint16
	Secret []byte
	TTL    time.Duration
}

// Enabled 报告是否配置了中继。
func (o RelayOptions) Enabled() bool { return o.Addr != "" || o.Port != 0 }

// Options 可注入配置。零值含义见 New 里的默认值表。
type Options struct {
	Now              func() time.Time
	HeartbeatTimeout time.Duration
	MaxDevices       int
	// MaxRegisterPerIP / MaxRegisterGlobal / RegisterWindow 是注册接口的限流参数。
	// 匿名注册是公开面：不限流就能用随机 device_id 把持久 TOFU 库（4096 条）写满，
	// 之后所有新设备注册都得到 INTERNAL，只能人工 reset（S-02）。
	MaxRegisterPerIP  int
	MaxRegisterGlobal int
	RegisterWindow    time.Duration
	// MaxSessions / MaxSessionsPerDevice / MaxCandidatesPerSession / SessionTTL 是
	// 会话表的上界与回收参数。没有它们时，一条匿名连接反复 connect 新 session_id
	// 就能让 sessions/candidates 无界增长（S-03）。
	MaxSessions             int
	MaxSessionsPerDevice    int
	MaxCandidatesPerSession int
	SessionTTL              time.Duration
	MaxFailPerIP            int
	// DisableFailLimit 关闭单来源失败限流（0 次上限；联调/现场排障用）。
	// 关掉之后同一个来源可以无限次试 6 位码：单线程几分钟就能扫完一整个码空间。
	DisableFailLimit bool
	FailWindow       time.Duration
	// MaxFailPerIPEntries ipLimiter 的条目上界（默认 0 → defaultMaxFailPerIPEntries）。
	// 上界是安全需求而不是调优项：限流键来自连接来源，攻击者换址就能让表无限增长。
	MaxFailPerIPEntries int
	// MaxAttemptsPerCode 单个配对码允许的失败尝试次数（P1-1，默认 5）。
	// 与 MaxFailPerIP 是**两个维度**：前者防"盯着一个码猜"，后者防"换码扫库"。
	MaxAttemptsPerCode int
	// CodeLock 单码失败达上限后的锁定时长（P1-1，默认 10 分钟）。
	CodeLock time.Duration
	// Identity 是跨会话的设备身份信任记录（device_id → 公钥）。
	//
	// nil = 不做持久 TOFU，只保留"同一条连接内 register 与 connect 自洽"的比对
	// （单测与内存用例）。生产由 app 按 --identity-store 打开：**默认值是"开着"**，
	// 因为这份记录的缺失不会报错，只会让"换钥"悄悄变成可以接受的行为。
	Identity *identity.Store
	// Logf 身份事件出口（identity_bound / identity_skipped / identity_rejected）。
	// nil = 不记录；生产由 app 注入带级别的 logger。
	Logf func(format string, args ...any)
	// Relay 中继授权签发配置（W2.3）。零值 = 不提供中继。
	Relay RelayOptions
	Rand  io.Reader
}

// Registry 唯一对外接口。
//
// W1.6 新增的一组方法是「带连接身份」的版本：Connect/ExchangeCandidate/Relay
// 保留为**不转推**的兼容壳，registry 单测与纯逻辑用例照旧；app 侧的连接循环
// 一律走 ConnectWithPeer / ExchangeCandidateFrom / RelayTo。
type Registry interface {
	Register(ctx context.Context, req RegisterRequest) (RegisterReply, error)
	Lookup(ctx context.Context, req LookupRequest) (LookupReply, error)
	Connect(ctx context.Context, sid SessionID, device DeviceID, remoteAddr string) error
	ExchangeCandidate(ctx context.Context, sid SessionID, c Candidate) error
	Relay(ctx context.Context, sid SessionID) (RelayGrant, error)
	Heartbeat(ctx context.Context, id DeviceID) error
	Sweep(ctx context.Context) int
	Close() error

	// W1.6：连接身份与会话转推。
	AttachPeer(ctx context.Context, peer Peer) error
	DetachPeer(ctx context.Context, peerID string)
	ConnectWithPeer(ctx context.Context, req ConnectRequest) error
	ExchangeCandidateFrom(ctx context.Context, sid SessionID, fromPeerID string, c Candidate) error
	SubmitPunch(ctx context.Context, sid SessionID, fromPeerID string, self PunchEndpoint) (PunchResult, error)
	RelayTo(ctx context.Context, sid SessionID, requester Peer) (RelayGrant, error)
	Stats() Stats
}

// Error 带协议错误码的错误。Code 取 protocol.ErrorCode（wire 值就是错误码名）。
type Error struct {
	Code       protocol.ErrorCode
	Msg        string
	RetryAfter time.Duration
}

func (e *Error) Error() string {
	if e == nil {
		return "<nil>"
	}
	if e.Msg == "" {
		return string(e.Code)
	}
	return string(e.Code) + ": " + e.Msg
}

// Is 让 `errors.Is(err, protocol.ErrorBusy)` 与 `errors.Is(err, &Error{Code: ...})` 都能匹配。
func (e *Error) Is(target error) bool {
	if e == nil {
		return false
	}
	var other *Error
	if errors.As(target, &other) {
		return other.Code == e.Code
	}
	if code, ok := target.(protocol.ErrorCode); ok {
		return code == e.Code
	}
	return false
}

func newError(code protocol.ErrorCode, format string, args ...any) *Error {
	return &Error{Code: code, Msg: fmt.Sprintf(format, args...)}
}

// 默认值。心跳超时来自协议生成物（signaling_heartbeat_timeout_ms，默认 30s），不在这里写死。
const (
	defaultMaxDevices = 10000
	// DefaultMaxFailPerIP 单来源失败默认上限（次 / 窗口）。
	DefaultMaxFailPerIP = 10
	defaultFailWindow   = time.Minute
	// defaultMaxFailPerIPEntries ipLimiter 同时跟踪的来源地址上限。
	// 取与 MaxDevices 同量级（1 万条，单条约 60 字节 ≈ 1 MB）：正常情况下计的是
	// 「有多少台机器在试配对码」，不会超过设备数；武装到万级已经是全网规模的 10 倍，
	// 再多就是换址洪泛，应该淘汰而不是继续吃内存。
	defaultMaxFailPerIPEntries = defaultMaxDevices

	defaultMaxRegisterPerIP  = 10
	defaultMaxRegisterGlobal = 60
	defaultRegisterWindow    = time.Minute

	defaultMaxSessions             = 4096
	defaultMaxSessionsPerDevice    = 64
	defaultMaxCandidatesPerSession = 32
	defaultSessionTTL              = 5 * time.Minute
)

type deviceState struct {
	device Device
	code   PairCode
	// peerID 指向当前承载这台设备的连接（AttachPeer 时写入，DetachPeer 时清空）。
	peerID string
}

type sessionState struct {
	device     DeviceID
	candidates []Candidate
	grant      RelayGrant
	// relayGen 是**本会话**已签发的中继票代数（从 1 起）。
	//
	// 为什么按会话而不是按角色：一张票只属于（session, role）这一对，但让两端共用
	// 同一个代数序列反而更好读——一次 RelayTo 给两端同一个代数，下一次申请整批 +1，
	// 中继按（session, role）比较时仍然严格单调。重授权（断链后重新申请）就靠它区分
	// "新一次授权"与"旧的同一次授权"。
	relayGen int64
	created  time.Time
	// updated 是会话最近一次活动（connect/candidate/punch/relay/连接摘除）的时刻。
	// 没有任何连接挂着的会话在 SessionTTL 之后由 Sweep 回收；不立即删是为了让
	// 同一 session_id 的重连沿用 relayGen 单调序列（删了会让新会话从 1 重新计数，
	// 被中继按旧代数拒成 superseded）。
	updated time.Time
	// peers 是会话内可接收转推的连接（请求方 + 目标设备连接）。
	peers map[string]Peer
	// punch 按连接 ID 记这一端最近一次上报的 UDP 打洞端点（schema_rev 23）。
	//
	// 为什么按连接而不是按设备：打洞端点是**这条连接这次会话**的映射，设备重连之后
	// NAT 可能已经换了端口，按设备存会让新连接继承一个必然失效的旧值。
	punch map[string]PunchEndpoint
	// punchArrived / punchRefused 记这一对事件是不是已经发过（schema_rev 28）。
	// 为什么需要：两端可以反复提交打洞端点（重打洞就是重新提交），而「两端都报了」
	// 这个事实只该在**第一次**成立时告诉两端 —— 否则主控端每次重打洞都会看到一次
	// "对端已到"，把它当成新事件去重置界面状态。peer_lost 会把它们清回 false。
	punchArrived bool
	punchRefused bool
}

type registry struct {
	opts Options

	mu sync.Mutex
	// registerMu 串行化 register 的「内存预检 → 持久 TOFU 落盘 → 内存提交」。
	// 大锁内不做 IO 的纪律不变；没有这把锁，两个并发注册可能在预检与提交之间
	// 改变设备表/码表，让被拒的注册已经落盘（S-02）。
	registerMu sync.Mutex
	devices    map[DeviceID]*deviceState
	codes      map[PairCode]DeviceID
	sessions   map[SessionID]*sessionState
	peers      map[string]Peer
	limiter    *ipLimiter
	codeGuard  *codeAttemptGuard
	// registerLimiter 按来源限流注册尝试；registerGlobal 是全站桶（键固定为空串）。
	registerLimiter *ipLimiter
	registerGlobal  *ipLimiter
	// relayIssuer 为 nil 表示本服务器不提供中继（Options.Relay 未配置）。
	// 只在 New 里建一次：每签一张票都 New 一次就等于每次重算同一把密钥。
	relayIssuer *relaytoken.Issuer
	closed      bool
}

// New 构造 Registry，补齐默认值。
func New(opts Options) (Registry, error) {
	if opts.Now == nil {
		opts.Now = time.Now
	}
	if opts.Rand == nil {
		opts.Rand = rand.Reader
	}
	if opts.HeartbeatTimeout <= 0 {
		opts.HeartbeatTimeout = heartbeatTimeoutFromProtocol()
	}
	if opts.MaxDevices <= 0 {
		opts.MaxDevices = defaultMaxDevices
	}
	// 关闭限流时保留 0：ipLimiter 把 0 当"不设上限"，而不是"默认值"。
	if opts.MaxFailPerIP <= 0 && !opts.DisableFailLimit {
		opts.MaxFailPerIP = DefaultMaxFailPerIP
	}
	if opts.FailWindow <= 0 {
		opts.FailWindow = defaultFailWindow
	}
	if opts.MaxFailPerIPEntries <= 0 {
		opts.MaxFailPerIPEntries = defaultMaxFailPerIPEntries
	}
	if opts.MaxRegisterPerIP <= 0 {
		opts.MaxRegisterPerIP = defaultMaxRegisterPerIP
	}
	if opts.MaxRegisterGlobal <= 0 {
		opts.MaxRegisterGlobal = defaultMaxRegisterGlobal
	}
	if opts.RegisterWindow <= 0 {
		opts.RegisterWindow = defaultRegisterWindow
	}
	if opts.MaxSessions <= 0 {
		opts.MaxSessions = defaultMaxSessions
	}
	if opts.MaxSessionsPerDevice <= 0 {
		opts.MaxSessionsPerDevice = defaultMaxSessionsPerDevice
	}
	if opts.MaxCandidatesPerSession <= 0 {
		opts.MaxCandidatesPerSession = defaultMaxCandidatesPerSession
	}
	if opts.SessionTTL <= 0 {
		opts.SessionTTL = defaultSessionTTL
	}

	// 中继配置要么完整、要么完全不给：Addr 与 Port 少一个、密钥缺失或过短，
	// 都在启动期拒绝。半开的后果是"签出一张永远验不过的票"，而客户端只会看到
	// 中继连不上 —— 那种故障没有人会先怀疑到配置上。
	var issuer *relaytoken.Issuer
	if opts.Relay.Enabled() {
		if opts.Relay.Addr == "" || opts.Relay.Port == 0 {
			return nil, fmt.Errorf("registry: 中继配置不完整（addr=%q port=%d），要么两个都给，要么都不给",
				opts.Relay.Addr, opts.Relay.Port)
		}
		made, err := relaytoken.NewIssuer(opts.Relay.Secret, opts.Relay.TTL, opts.Now, opts.Rand)
		if err != nil {
			return nil, fmt.Errorf("registry: 中继密钥不可用：%w", err)
		}
		issuer = made
	}

	return &registry{
		opts:            opts,
		devices:         make(map[DeviceID]*deviceState),
		codes:           make(map[PairCode]DeviceID),
		sessions:        make(map[SessionID]*sessionState),
		peers:           make(map[string]Peer),
		limiter:         newIPLimiter(opts.MaxFailPerIP, opts.FailWindow, opts.MaxFailPerIPEntries),
		codeGuard:       newCodeAttemptGuard(opts.maxAttemptsPerCode(), opts.codeLockDuration()),
		registerLimiter: newIPLimiter(opts.MaxRegisterPerIP, opts.RegisterWindow, opts.MaxFailPerIPEntries),
		registerGlobal:  newIPLimiter(opts.MaxRegisterGlobal, opts.RegisterWindow, 1),
		relayIssuer:     issuer,
	}, nil
}

func ctxError(ctx context.Context) error {
	if ctx == nil {
		return nil
	}
	if err := ctx.Err(); err != nil {
		return newError(protocol.ErrorTimeout, "context 结束：%v", err)
	}
	return nil
}

func (r *registry) Register(ctx context.Context, req RegisterRequest) (RegisterReply, error) {
	if err := ctxError(ctx); err != nil {
		return RegisterReply{}, err
	}
	if req.DeviceID == "" {
		return RegisterReply{}, newError(protocol.ErrorAuthFailed, "device_id 不能为空")
	}

	// 注册限流：在任何持久化/内存副作用之前。匿名注册是公开面，不限流就能用随机
	// device_id 把持久 TOFU 库（4096 条）写满，之后所有新设备注册都 INTERNAL。
	r.mu.Lock()
	closed := r.closed
	r.mu.Unlock()
	if closed {
		return RegisterReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	now := r.opts.Now()
	if allowed, retryAfter := r.registerLimiter.hit(req.RemoteAddr, now); !allowed {
		return RegisterReply{}, rateLimitedError(
			fmt.Sprintf("注册尝试次数过多（%d 次 / %s）", r.opts.MaxRegisterPerIP, r.opts.RegisterWindow), retryAfter)
	}
	if allowed, retryAfter := r.registerGlobal.hit("", now); !allowed {
		return RegisterReply{}, rateLimitedError(
			fmt.Sprintf("全站注册尝试次数过多（%d 次 / %s）", r.opts.MaxRegisterGlobal, r.opts.RegisterWindow), retryAfter)
	}

	// 配对码必填（schema_rev 19：服务端不再生成任何码）—— 校验放在落盘与内存记录之前：
	// 被拒的注册不该在 TOFU 库里留下一条身份绑定，那是磁盘上的持久副作用（用户会因为
	// 一次从未成功的注册看到 IDENTITY_CHANGED）。也不建立任何内存记录：不留半条注册、
	// 不占码表。
	//
	// 规范化也必须在 bindIdentity 之前：带空格/连字符/小写的输入落到「格式不合法」时
	// 同样不能留下身份绑定（" " 这种输入非空但规范化后为空，走的正是这条）。
	if req.PairCode == "" {
		return RegisterReply{}, newError(protocol.ErrorPairCodeRequired,
			"本服务器要求被控端自设配对码（%s）：在被控端指定后再注册", pairCodeFormatHint)
	}
	code, codeValid := NormalizePairCode(string(req.PairCode))
	if !codeValid {
		return RegisterReply{}, newError(protocol.ErrorPairCodeInvalid,
			"自设配对码格式不合法（需要 %s）", pairCodeFormatHint)
	}

	// 串行化 register：内存预检 → 持久 TOFU 落盘 → 内存提交。
	// 预检与提交之间不能有别的 register 改变设备表/码表，否则被拒的注册可能已经落盘。
	r.registerMu.Lock()
	defer r.registerMu.Unlock()

	// 预检（纯内存）：设备表满 / 码被另一台在线设备占用都在落盘之前判定。
	// 被拒的注册不能留下磁盘上的身份绑定（S-02）。
	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return RegisterReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	if _, exists := r.devices[req.DeviceID]; !exists && len(r.devices) >= r.opts.MaxDevices {
		r.mu.Unlock()
		return RegisterReply{}, newError(protocol.ErrorInternal, "设备表已满（上限 %d）", r.opts.MaxDevices)
	}
	// 冲突 = 这个码正被**另一台**在线设备占着。同一台设备重复注册自己的码
	// （重连、心跳恢复、改完监听参数重来）必须成功：那是最常见的一条路，
	// 判成冲突会让宿主再也起不来。判据因此是「映射到的 device_id 是不是自己」，
	// 而不是「码在不在表里」。
	if owner, taken := r.codes[code]; taken && owner != req.DeviceID {
		r.mu.Unlock()
		return RegisterReply{}, newError(protocol.ErrorPairCodeTaken,
			"配对码 %s 已被另一台在线被控端占用", code)
	}
	r.mu.Unlock()

	// 持久 TOFU 在内存预检通过之后才落盘：被拒的注册（设备表满 / 码被占）不能留下
	// 磁盘上的身份绑定。它自己带锁且做文件 IO，所以在大锁之外，见 identity.go 的说明。
	if err := r.bindIdentity(string(req.DeviceID), req.PubKey); err != nil {
		return RegisterReply{}, err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return RegisterReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	now = r.opts.Now()
	// 复核：registerMu 串行化了 register，Sweep/Lookup 只会删记录（释放容量），
	// Close 也会先拿 registerMu，所以预检结论在这里必然仍然成立。
	if _, exists := r.devices[req.DeviceID]; !exists && len(r.devices) >= r.opts.MaxDevices {
		return RegisterReply{}, newError(protocol.ErrorInternal, "设备表已满（上限 %d）", r.opts.MaxDevices)
	}
	if owner, taken := r.codes[code]; taken && owner != req.DeviceID {
		return RegisterReply{}, newError(protocol.ErrorPairCodeTaken,
			"配对码 %s 已被另一台在线被控端占用", code)
	}

	// 重复注册：撤销旧码（旧码必须立即失效，否则会留下两条入场券），但**不动已有会话**。
	// 换自设码也走这里：用户改了码，旧码立即作废，正是「有效期到下次修改为止」。
	if previous, ok := r.devices[req.DeviceID]; ok && previous.code != "" {
		delete(r.codes, previous.code)
	}

	state := &deviceState{
		device: Device{
			ID:           req.DeviceID,
			PubKey:       append([]byte(nil), req.PubKey...),
			Candidates:   append([]Candidate(nil), req.Candidates...),
			Capabilities: append([]string(nil), req.Capabilities...),
			Profile:      req.Profile,
			// 深拷贝：注册请求与 registry 内部状态不能共享底层数组（并发下会被改）。
			Displays: append([]Display(nil), req.Displays...),
			// 会话通道身份（schema_rev 15）：只存宿主自报的那一份，lookup 原样回传。
			// 服务器不校验也不补造——它没有能力判断这个 pin 对不对，而"替宿主编一个"
			// 会让客户端的 pin 校验失去意义。
			SessionPin: req.SessionPin,
			LastSeen:   now,
		},
		code: code,
	}
	r.devices[req.DeviceID] = state
	r.codes[code] = req.DeviceID
	// 码的主人回来了，这张码的失败计数必须清零（2026-12-10，COL-242）。
	// 掉线那十几秒里主控端的每次重试都被记成一次「猜错」；不清零的话宿主早已重新注册，
	// 主控端却继续吃 RATE_LIMITED —— 而那条文案里带「配对码」三个字，界面上翻出来就是
	// 「配对码无效」，用户看着一张没改过的码被拒。防猜不受影响：攻击者没有办法让别人的
	// 设备重新注册（TOFU 绑公钥、PAIR_CODE_TAKEN 挡住占码）。
	r.codeGuard.reset(code)

	return RegisterReply{DeviceID: req.DeviceID}, nil
}

// invalidPairCodeMessage 配对码「无效/不可用」的**唯一**文案（P1-1 硬化）。
//
// "码不存在" / "码已被使用" / "码对应的设备已离线" 三种情况在 wire 上必须
// **完全不可区分**：三者回同一个错误码 + 同一段文案 + 同一个 retry_after（0）。
// 区分它们等于免费告诉攻击者"这个码存在过"——那会把 10^6 的搜索空间
// 缩小成"最近注册过的码"，爆破成本降一到两个数量级。
// PAIR_CODE_EXPIRED 是协议冻结码（保留编号与客户端兼容分支），rev 19 起配对码长期有效，
// 服务端不再产生它 —— 所以这里没有例外，三种情况一律回同一个码与文案。
const invalidPairCodeMessage = "配对码无效或不可用"

func (r *registry) Lookup(ctx context.Context, req LookupRequest) (LookupReply, error) {
	if err := ctxError(ctx); err != nil {
		return LookupReply{}, err
	}
	// 规范化在**进节流器之前**：单码节流按规范化后的码计数，否则 ABCD-1234 / abcd1234 /
	// ABCD 1234 各自算一个键，同一张码的尝试次数被输入写法放大若干倍（锁就白设了）。
	// 空输入与非空但格式不合法的输入在这里同样处置：都是 PAIR_CODE_INVALID。
	code, codeValid := NormalizePairCode(string(req.Code))
	if !codeValid {
		// 没法规范化的输入键不了「单码」（它不可能是任何设备的码），但仍然是一次失败的查询：
		// 计入 IP 维度，与「猜一个不存在的码」同等对待。不计数就等于在这里留了一条
		// 绕过 ipLimiter 的旁路 —— 规范化改动**不能**顺手把限流放宽。
		r.mu.Lock()
		now := r.opts.Now()
		allowed, retryAfter := r.limiter.allow(req.RemoteAddr, now)
		if allowed {
			r.limiter.fail(req.RemoteAddr, now)
		}
		r.mu.Unlock()
		if !allowed {
			return LookupReply{}, rateLimitedError(
				fmt.Sprintf("配对码尝试次数过多（%d 次 / %s）", r.opts.MaxFailPerIP, r.opts.FailWindow), retryAfter)
		}
		return LookupReply{}, newError(protocol.ErrorPairCodeInvalid, invalidPairCodeMessage)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return LookupReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	now := r.opts.Now()

	// 第一道闸：单码节流（防"盯着一个码猜"）。放在 IP 限流之前——
	// 单码锁定是更强的信号，retry_after 也更准（锁到该码过期）。
	if allowed, retryAfter := r.codeGuard.allow(req.RemoteAddr, code, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("该配对码尝试次数过多（上限 %d 次）", r.opts.maxAttemptsPerCode()), retryAfter)
	}
	// 第二道闸：单 IP 失败率（既有语义，未改动）。
	if allowed, retryAfter := r.limiter.allow(req.RemoteAddr, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("配对码尝试次数过多（%d 次 / %s）", r.opts.MaxFailPerIP, r.opts.FailWindow), retryAfter)
	}

	state, ok := r.deviceForCodeLocked(code)
	if !ok {
		r.rejectCodeLocked(code, req.RemoteAddr, now)
		return LookupReply{}, newError(protocol.ErrorPairCodeInvalid, invalidPairCodeMessage)
	}
	// 自设码长期有效：查询**不消费**它，也不做过期判定（码没有到期时间）。
	// 消费 = 码失效，与「自己定一个一直用」直接冲突，用户第二次连接看到的就是
	// PAIR_CODE_INVALID（正是"连不上但不知道为什么"）。
	r.codeGuard.reset(code)
	r.limiter.success(req.RemoteAddr)

	return LookupReply{
		Device:     state.device,
		Candidates: append([]Candidate(nil), state.device.Candidates...),
	}, nil
}

// deviceForCodeLocked 用配对码找到设备状态；找不到/不一致都返回 (nil, false)。
//
// 这里的常量时间复核（P1-1 要求）针对的是**值的比较**：
//
//	map 命中只能说明"存在这个键"，值的等值判断如果写成 `stored == code`，
//	Go 的字符串比较会在第一个不同字节处短路——对于 6 位定长码这几乎没有
//	可利用的时序差，但同样的代码一旦被复用到"码前缀匹配""pin 比较"这类
//	变长场景就会形成真oracle。因此统一走 secure.ConstantTimeEqualString，
//	让"比较机密值"这件事在本仓库只有一个写法（另一处是 secure.PinSet.Verify）。
//
// map 本身的存在性泄漏（哈希命中 vs 未命中）无法在这一层消除，
// 已由统一文案 + 恒定 retry_after 在**语义层**抹平（见 invalidPairCodeMessage）。
func (r *registry) deviceForCodeLocked(code PairCode) (*deviceState, bool) {
	deviceID, ok := r.codes[code]
	if !ok {
		return nil, false
	}
	state, ok := r.devices[deviceID]
	if !ok {
		delete(r.codes, code) // 码指向的设备已不在表里：顺手清理悬空索引
		return nil, false
	}
	if !secure.ConstantTimeEqualString(string(state.code), string(code)) {
		return nil, false
	}
	return state, true
}

// rejectCodeLocked 记录一次配对码失败：计单码失败、必要时销毁该码、计 IP 失败。
func (r *registry) rejectCodeLocked(code PairCode, requesterAddr string, now time.Time) {
	r.codeGuard.fail(requesterAddr, code, now)
	if r.codeGuard.lockedFor(code, now) > 0 {
		// 达上限：**销毁**该码（推导见 codeguard.go 头部）。
		// 合法用户重新 register 即可拿到新码，代价远小于"允许慢速磨码"。
		delete(r.codes, code)
	}
	r.limiter.fail(requesterAddr, now)
}

// Connect 是 ConnectWithPeer 的兼容壳：不带请求方身份、不注册任何对端。
func (r *registry) Connect(ctx context.Context, sid SessionID, device DeviceID, remoteAddr string) error {
	return r.ConnectWithPeer(ctx, ConnectRequest{
		SessionID:  sid,
		Target:     device,
		RemoteAddr: remoteAddr,
	})
}

// ExchangeCandidate 是 ExchangeCandidateFrom 的兼容壳（只落库，不转推）。
func (r *registry) ExchangeCandidate(ctx context.Context, sid SessionID, c Candidate) error {
	return r.ExchangeCandidateFrom(ctx, sid, "", c)
}

// Relay 是 RelayTo 的兼容壳（不推送）。
func (r *registry) Relay(ctx context.Context, sid SessionID) (RelayGrant, error) {
	return r.RelayTo(ctx, sid, Peer{})
}

// String 让 DeviceID 在拼接调试字符串时不必显式转换。
func (d DeviceID) String() string { return string(d) }

func (r *registry) Heartbeat(ctx context.Context, id DeviceID) error {
	if err := ctxError(ctx); err != nil {
		return err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}
	if err := r.touchLocked(id, r.opts.Now()); err != nil {
		return err
	}
	return nil
}

func (r *registry) Sweep(ctx context.Context) int {
	if ctx != nil && ctx.Err() != nil {
		return 0
	}
	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return 0
	}
	now := r.opts.Now()
	removed, losses := r.sweepLocked(now)
	// 两张节流表同样要清理：不加这一步，随机码/换址洪泛（每个键一条记录）
	// 会让节流表变成内存放大面——它恰恰是攻击者最容易触发的路径。
	_ = r.codeGuard.sweep(now)
	_ = r.limiter.sweep(now)
	_ = r.registerLimiter.sweep(now)
	_ = r.registerGlobal.sweep(now)
	r.mu.Unlock()
	// peer_lost 在解锁之后送（锁内不做 IO）；被清掉的设备的那条连接同样算"它走了"。
	r.deliverLosses(losses)
	return removed
}

func (r *registry) Close() error {
	// 先拿 registerMu：等在飞的 register 走完「预检 → 落盘 → 提交」，再置 closed。
	// 否则 Close 可能插在 bindIdentity 与提交之间，留下一条没有内存记录的持久绑定。
	r.registerMu.Lock()
	defer r.registerMu.Unlock()
	r.mu.Lock()
	defer r.mu.Unlock()
	r.closed = true
	return nil
}
