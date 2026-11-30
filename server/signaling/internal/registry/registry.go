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
	// PairCode 是宿主请求的**自设**配对码（schema_rev 17，可选）。
	//
	// 空 = 服务器随机生成一次性码（与 rev 16 完全一致）；非空 = 用这个码，且它长期有效：
	// 不随 TTL 过期、不因一次 lookup 被消费，只有该设备换码或离线才失效。
	// 格式校验放在 Register 里（而不是让调用方各自判断），保证「什么算合法码」只有一处。
	PairCode PairCode
}

// RegisterReply 注册结果（含本次生效的配对码）。
type RegisterReply struct {
	DeviceID  DeviceID
	PairCode  PairCode
	ExpiresAt time.Time
}

// LookupRequest 配对码查询入参。
type LookupRequest struct {
	Code PairCode
	// RemoteAddr 是**服务器观测到的**连接来源地址（app 层从 conn.RemoteAddr() 取），
	// 不是 wire 上的 lookup.requester_addr。后者是客户端自填字段，只作审计用途：
	// 拿它做限流键等于让客户端自己决定要不要被限（P0-1）。
	RemoteAddr string
}

// LookupReply 查询结果。
type LookupReply struct {
	Device     Device
	Candidates []Candidate
	ExpiresAt  time.Time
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
	Now func() time.Time
	// PairCodeTTL 配对码有效期（0 = 用 DefaultPairCodeTTL）。
	PairCodeTTL time.Duration
	// PairCodeNoExpiry 关闭配对码有效期（联调/现场排障用的临时放行）。
	//
	// 为什么不复用 PairCodeTTL = 0：那个零值在这里的语义已经是"用默认 10 分钟"。
	// 让同一个零值再表示"永不过期"，就是把两种相反的含义压在一位上 ——
	// 调用方漏填一个字段就静默变成永不失效。安全开关不能靠猜。
	PairCodeNoExpiry bool
	HeartbeatTimeout time.Duration
	MaxDevices       int
	MaxFailPerIP     int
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
	// CodeLock 单码失败达上限后的锁定时长（P1-1，默认 10 分钟 = 默认 TTL）。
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

// 默认值。心跳超时来自协议生成物（3s × 3 次），不在这里写死 9s。
const (
	// DefaultPairCodeTTL 配对码默认有效期。
	// 导出是为了让命令行默认值与这里同源：launch.go 的 -pair-code-ttl 直接拿它当默认值，
	// 不在第二处再写一遍 10 分钟（写两遍就迟早只改一处）。
	DefaultPairCodeTTL = 10 * time.Minute
	defaultMaxDevices  = 10000
	// DefaultMaxFailPerIP 单来源失败默认上限（次 / 窗口）。
	DefaultMaxFailPerIP = 10
	defaultFailWindow   = time.Minute
	// defaultMaxFailPerIPEntries ipLimiter 同时跟踪的来源地址上限。
	// 取与 MaxDevices 同量级（1 万条，单条约 60 字节 ≈ 1 MB）：正常情况下计的是
	// 「有多少台机器在试配对码」，不会超过设备数；武装到万级已经是全网规模的 10 倍，
	// 再多就是换址洪泛，应该淘汰而不是继续吃内存。
	defaultMaxFailPerIPEntries = defaultMaxDevices
)

type deviceState struct {
	device      Device
	code        PairCode
	codeExpires time.Time
	// codePersistent 表示这个码是宿主自设的（schema_rev 17）。
	//
	// 与 codeExpires 的零值**不是一回事**：--pair-code-ttl=0 也会让随机码不过期，
	// 但那个码查一次仍然销毁（运维开关只关掉时间闸）；自设码的语义是「一直用」，
	// 所以它必须同时免于过期与免于消费。写成一位而不是两条零值判断，
	// 是为了让 Lookup / Sweep / Register 三处读同一个事实。
	codePersistent bool
	codeUsed       bool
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
	// peers 是会话内可接收转推的连接（请求方 + 目标设备连接）。
	peers map[string]Peer
}

type registry struct {
	opts Options

	mu        sync.Mutex
	devices   map[DeviceID]*deviceState
	codes     map[PairCode]DeviceID
	sessions  map[SessionID]*sessionState
	peers     map[string]Peer
	limiter   *ipLimiter
	codeGuard *codeAttemptGuard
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
	if opts.PairCodeTTL <= 0 {
		opts.PairCodeTTL = DefaultPairCodeTTL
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
		opts:        opts,
		devices:     make(map[DeviceID]*deviceState),
		codes:       make(map[PairCode]DeviceID),
		sessions:    make(map[SessionID]*sessionState),
		peers:       make(map[string]Peer),
		limiter:     newIPLimiter(opts.MaxFailPerIP, opts.FailWindow, opts.MaxFailPerIPEntries),
		codeGuard:   newCodeAttemptGuard(opts.maxAttemptsPerCode(), opts.codeLockDuration()),
		relayIssuer: issuer,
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

	// 持久 TOFU 先于内存记录：被拒的注册不能撤掉既有设备的配对码（下面重复注册会撤旧码）。
	// 它自己带锁且做文件 IO，所以在大锁之外，见 identity.go 的说明。
	if err := r.bindIdentity(string(req.DeviceID), req.PubKey); err != nil {
		return RegisterReply{}, err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return RegisterReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	now := r.opts.Now()

	if _, exists := r.devices[req.DeviceID]; !exists && len(r.devices) >= r.opts.MaxDevices {
		return RegisterReply{}, newError(protocol.ErrorInternal, "设备表已满（上限 %d）", r.opts.MaxDevices)
	}

	requested := req.PairCode
	if requested != "" && !ValidPairCode(requested) {
		// 格式错与被占用必须分开报：前者是宿主的参数问题（改 --pair-code 就能过），
		// 后者要去改码或者把另一台机器停掉。混成一条，用户只会反复试同一个码。
		return RegisterReply{}, newError(protocol.ErrorPairCodeInvalid,
			"自设配对码格式不合法（需要 %d 位十进制数字）", PairCodeDigits)
	}
	persistent := requested != ""

	var code PairCode
	if persistent {
		// 冲突 = 这个码正被**另一台**在线设备占着。同一台设备重复注册自己的码
		// （重连、心跳恢复、改完监听参数重来）必须成功：那是最常见的一条路，
		// 判成冲突会让宿主再也起不来。判据因此是「映射到的 device_id 是不是自己」，
		// 而不是「码在不在表里」。
		if owner, taken := r.codes[requested]; taken && owner != req.DeviceID {
			return RegisterReply{}, newError(protocol.ErrorPairCodeTaken,
				"配对码 %s 已被另一台在线被控端占用", requested)
		}
		code = requested
	} else {
		var err error
		code, err = r.newPairCodeLocked()
		if err != nil {
			return RegisterReply{}, newError(protocol.ErrorInternal, "配对码生成失败：%v", err)
		}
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
		code:           code,
		codeExpires:    r.codeExpiryDeadline(now, persistent),
		codePersistent: persistent,
	}
	r.devices[req.DeviceID] = state
	r.codes[code] = req.DeviceID

	return RegisterReply{DeviceID: req.DeviceID, PairCode: code, ExpiresAt: state.codeExpires}, nil
}

// codeExpiryDeadline 算出新码的失效时刻。零值 = 永不过期。
//
// 两种永不过期：宿主自设码（persistent，schema_rev 17）与运维开关 PairCodeNoExpiry。
// 区别在 Lookup：自设码可重复使用，运维开关下的随机码仍然一次性。
//
// 用零值而不是"很远的未来"：ExpiresAt 会原样发给客户端当倒计时显示，
// 而 0 在既有协议里已经约定为"未设置/无到期"（native/common/src/session/input_grant.cpp）。
func (r *registry) codeExpiryDeadline(now time.Time, persistent bool) time.Time {
	if persistent || r.opts.PairCodeNoExpiry {
		return time.Time{}
	}
	return now.Add(r.opts.PairCodeTTL)
}

// codeExpired 报告配对码是否已失效。零值 codeExpires = 永不过期。
//
// 发放（Register）、查找（Lookup）、清扫（Sweep）三处共用这一个判据：
// 三处各写一遍 `now.Before` 就会在改语义时漏掉一处 —— 漏在 Sweep 上是"码被悄悄删掉"，
// 漏在 Lookup 上是"放行开关只在写路径生效"。
func (r *registry) codeExpired(state *deviceState, now time.Time) bool {
	if state.codeExpires.IsZero() {
		return false
	}
	return !now.Before(state.codeExpires)
}

// newPairCodeLocked 生成一个当前未被占用的 6 位码。调用方必须持锁。
func (r *registry) newPairCodeLocked() (PairCode, error) {
	for attempt := 0; attempt < 32; attempt++ {
		code, err := GeneratePairCode(r.opts.Rand)
		if err != nil {
			return "", err
		}
		if _, taken := r.codes[code]; !taken {
			return code, nil
		}
	}
	return "", errors.New("pair code 空间冲突过多")
}

// invalidPairCodeMessage 配对码「无效/不可用」的**唯一**文案（P1-1 硬化）。
//
// "码不存在" / "码已被使用" / "码对应的设备已离线" 三种情况在 wire 上必须
// **完全不可区分**：三者回同一个错误码 + 同一段文案 + 同一个 retry_after（0）。
// 区分它们等于免费告诉攻击者"这个码存在过"——那会把 10^6 的搜索空间
// 缩小成"最近注册过的码"，爆破成本降一到两个数量级。
// 唯一例外是 PAIR_CODE_EXPIRED（协议冻结码，见 Lookup 里的说明）。
const invalidPairCodeMessage = "配对码无效或不可用"

func (r *registry) Lookup(ctx context.Context, req LookupRequest) (LookupReply, error) {
	if err := ctxError(ctx); err != nil {
		return LookupReply{}, err
	}
	if req.Code == "" {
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
	if allowed, retryAfter := r.codeGuard.allow(req.RemoteAddr, req.Code, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("该配对码尝试次数过多（上限 %d 次）", r.opts.maxAttemptsPerCode()), retryAfter)
	}
	// 第二道闸：单 IP 失败率（既有语义，未改动）。
	if allowed, retryAfter := r.limiter.allow(req.RemoteAddr, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("配对码尝试次数过多（%d 次 / %s）", r.opts.MaxFailPerIP, r.opts.FailWindow), retryAfter)
	}

	state, ok := r.deviceForCodeLocked(req.Code)
	if !ok {
		r.rejectCodeLocked(req.Code, req.RemoteAddr, now)
		return LookupReply{}, newError(protocol.ErrorPairCodeInvalid, invalidPairCodeMessage)
	}
	if r.codeExpired(state, now) {
		delete(r.codes, req.Code)
		r.rejectCodeLocked(req.Code, req.RemoteAddr, now)
		// 例外说明：PAIR_CODE_EXPIRED 是 protocol.toml 冻结的错误码，语义是
		// "码存在但已过期，请重新注册"。它确实泄漏"该码曾注册过"，但
		// ① 改动会让三端错误码表与既有 QA 用例同时失效（协议不兼容）；
		// ② 泄漏面仅限"曾经存在"，攻击者拿不到任何可用信息。
		// 结论：保留该码，并把它写进 reports/p1-1-tls.md 的"已知信息泄漏"清单。
		return LookupReply{}, newError(protocol.ErrorPairCodeExpired, "配对码已过期（TTL %s）", r.opts.PairCodeTTL)
	}

	// 自设码长期有效：查询**不消费**它。消费 = 码失效，与「自己定一个一直用」直接冲突，
	// 而用户第二次连接时看到的就是 PAIR_CODE_INVALID（正是"连不上但不知道为什么"）。
	// 随机码保持一次性：查成功即焚，第二次必然 PAIR_CODE_INVALID。
	if !state.codePersistent {
		delete(r.codes, req.Code)
		state.codeUsed = true
	}
	r.codeGuard.reset(req.Code)
	r.limiter.success(req.RemoteAddr)

	return LookupReply{
		Device:     state.device,
		Candidates: append([]Candidate(nil), state.device.Candidates...),
		ExpiresAt:  state.codeExpires,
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
	defer r.mu.Unlock()
	if r.closed {
		return 0
	}
	now := r.opts.Now()
	removed := r.sweepLocked(now)
	// 两张节流表同样要清理：不加这一步，随机码/换址洪泛（每个键一条记录）
	// 会让节流表变成内存放大面——它恰恰是攻击者最容易触发的路径。
	_ = r.codeGuard.sweep(now)
	_ = r.limiter.sweep(now)
	return removed
}

func (r *registry) Close() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.closed = true
	return nil
}
