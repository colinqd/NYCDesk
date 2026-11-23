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

	"nycdesk/signaling/internal/protocol"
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

// Device 一台已注册设备。
type Device struct {
	ID           DeviceID
	PubKey       []byte
	Candidates   []Candidate
	Capabilities []string
	Profile      string
	Addr         string
	LastSeen     time.Time
}

// RegisterRequest 注册入参。
type RegisterRequest struct {
	DeviceID     DeviceID
	PubKey       []byte
	Candidates   []Candidate
	Capabilities []string
	Profile      string
}

// RegisterReply 注册结果（含一次性配对码）。
type RegisterReply struct {
	DeviceID  DeviceID
	PairCode  PairCode
	ExpiresAt time.Time
}

// LookupRequest 配对码查询入参。
type LookupRequest struct {
	Code          PairCode
	RequesterAddr string
}

// LookupReply 查询结果。
type LookupReply struct {
	Device     Device
	Candidates []Candidate
	ExpiresAt  time.Time
}

// RelayGrant 中继授权（P0 只下发占位值，真实 TURN 在 P2）。
type RelayGrant struct {
	Addr      string
	Port      uint16
	Token     string
	ExpiresAt time.Time
}

// Options 可注入配置。零值含义见 New 里的默认值表。
type Options struct {
	Now              func() time.Time
	PairCodeTTL      time.Duration
	HeartbeatTimeout time.Duration
	MaxDevices       int
	MaxFailPerIP     int
	FailWindow       time.Duration
	// MaxAttemptsPerCode 单个配对码允许的失败尝试次数（P1-1，默认 5）。
	// 与 MaxFailPerIP 是**两个维度**：前者防"盯着一个码猜"，后者防"换码扫库"。
	MaxAttemptsPerCode int
	// CodeLock 单码失败达上限后的锁定时长（P1-1，默认 10 分钟 = 默认 TTL）。
	CodeLock time.Duration
	Rand     io.Reader
}

// Registry 唯一对外接口。
type Registry interface {
	Register(ctx context.Context, req RegisterRequest) (RegisterReply, error)
	Lookup(ctx context.Context, req LookupRequest) (LookupReply, error)
	Connect(ctx context.Context, sid SessionID, device DeviceID, remoteAddr string) error
	ExchangeCandidate(ctx context.Context, sid SessionID, c Candidate) error
	Relay(ctx context.Context, sid SessionID) (RelayGrant, error)
	Heartbeat(ctx context.Context, id DeviceID) error
	Sweep(ctx context.Context) int
	Close() error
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
	defaultPairCodeTTL          = 10 * time.Minute
	defaultMaxDevices           = 10000
	defaultMaxFailPerIP         = 10
	defaultFailWindow           = time.Minute
	relayPlaceholderPort uint16 = 0 // P2 才接入真实 TURN
)

type deviceState struct {
	device      Device
	code        PairCode
	codeExpires time.Time
	codeUsed    bool
}

type sessionState struct {
	device     DeviceID
	candidates []Candidate
	grant      RelayGrant
	created    time.Time
}

type registry struct {
	opts Options

	mu        sync.Mutex
	devices   map[DeviceID]*deviceState
	codes     map[PairCode]DeviceID
	sessions  map[SessionID]*sessionState
	limiter   *ipLimiter
	codeGuard *codeAttemptGuard
	closed    bool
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
		opts.PairCodeTTL = defaultPairCodeTTL
	}
	if opts.HeartbeatTimeout <= 0 {
		opts.HeartbeatTimeout = heartbeatTimeoutFromProtocol()
	}
	if opts.MaxDevices <= 0 {
		opts.MaxDevices = defaultMaxDevices
	}
	if opts.MaxFailPerIP <= 0 {
		opts.MaxFailPerIP = defaultMaxFailPerIP
	}
	if opts.FailWindow <= 0 {
		opts.FailWindow = defaultFailWindow
	}
	return &registry{
		opts:      opts,
		devices:   make(map[DeviceID]*deviceState),
		codes:     make(map[PairCode]DeviceID),
		sessions:  make(map[SessionID]*sessionState),
		limiter:   newIPLimiter(opts.MaxFailPerIP, opts.FailWindow),
		codeGuard: newCodeAttemptGuard(opts.maxAttemptsPerCode(), opts.codeLockDuration()),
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

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return RegisterReply{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	now := r.opts.Now()

	if _, exists := r.devices[req.DeviceID]; !exists && len(r.devices) >= r.opts.MaxDevices {
		return RegisterReply{}, newError(protocol.ErrorInternal, "设备表已满（上限 %d）", r.opts.MaxDevices)
	}

	code, err := r.newPairCodeLocked()
	if err != nil {
		return RegisterReply{}, newError(protocol.ErrorInternal, "配对码生成失败：%v", err)
	}

	// 重复注册：撤销旧码（旧码必须立即失效，否则会留下两条入场券），但**不动已有会话**。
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
			LastSeen:     now,
		},
		code:        code,
		codeExpires: now.Add(r.opts.PairCodeTTL),
	}
	r.devices[req.DeviceID] = state
	r.codes[code] = req.DeviceID

	return RegisterReply{DeviceID: req.DeviceID, PairCode: code, ExpiresAt: state.codeExpires}, nil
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
	if allowed, retryAfter := r.codeGuard.allow(req.RequesterAddr, req.Code, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("该配对码尝试次数过多（上限 %d 次）", r.opts.maxAttemptsPerCode()), retryAfter)
	}
	// 第二道闸：单 IP 失败率（既有语义，未改动）。
	if allowed, retryAfter := r.limiter.allow(req.RequesterAddr, now); !allowed {
		return LookupReply{}, rateLimitedError(
			fmt.Sprintf("配对码尝试次数过多（%d 次 / %s）", r.opts.MaxFailPerIP, r.opts.FailWindow), retryAfter)
	}

	state, ok := r.deviceForCodeLocked(req.Code)
	if !ok {
		r.rejectCodeLocked(req.Code, req.RequesterAddr, now)
		return LookupReply{}, newError(protocol.ErrorPairCodeInvalid, invalidPairCodeMessage)
	}
	if !now.Before(state.codeExpires) {
		delete(r.codes, req.Code)
		r.rejectCodeLocked(req.Code, req.RequesterAddr, now)
		// 例外说明：PAIR_CODE_EXPIRED 是 protocol.toml 冻结的错误码，语义是
		// "码存在但已过期，请重新注册"。它确实泄漏"该码曾注册过"，但
		// ① 改动会让三端错误码表与既有 QA 用例同时失效（协议不兼容）；
		// ② 泄漏面仅限"曾经存在"，攻击者拿不到任何可用信息。
		// 结论：保留该码，并把它写进 reports/p1-1-tls.md 的"已知信息泄漏"清单。
		return LookupReply{}, newError(protocol.ErrorPairCodeExpired, "配对码已过期（TTL %s）", r.opts.PairCodeTTL)
	}

	// 一次性：查询成功即销毁，第二次必然 PAIR_CODE_INVALID。
	delete(r.codes, req.Code)
	state.codeUsed = true
	r.codeGuard.reset(req.Code)
	r.limiter.success(req.RequesterAddr)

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

func (r *registry) Connect(ctx context.Context, sid SessionID, device DeviceID, remoteAddr string) error {
	if err := ctxError(ctx); err != nil {
		return err
	}
	if sid == "" {
		return newError(protocol.ErrorInternal, "session_id 不能为空")
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}
	state, ok := r.devices[device]
	if !ok {
		return newError(protocol.ErrorDeviceOffline, "设备 %s 未注册或已被心跳清理", device)
	}
	if existing, exists := r.sessions[sid]; exists && existing.device != device {
		return newError(protocol.ErrorBusy, "会话 %s 已绑定到设备 %s", sid, existing.device)
	}

	r.sessions[sid] = &sessionState{device: device, created: r.opts.Now()}
	if remoteAddr != "" {
		state.device.Addr = remoteAddr
	}
	return nil
}

func (r *registry) ExchangeCandidate(ctx context.Context, sid SessionID, c Candidate) error {
	if err := ctxError(ctx); err != nil {
		return err
	}
	if c.Addr == "" || c.Port == 0 {
		return newError(protocol.ErrorNetworkUnreachable, "候选不完整：addr=%q port=%d", c.Addr, c.Port)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return newError(protocol.ErrorInternal, "registry 已关闭")
	}
	session, ok := r.sessions[sid]
	if !ok {
		return newError(protocol.ErrorDeviceOffline, "会话 %s 不存在", sid)
	}
	for _, existing := range session.candidates {
		if existing.Addr == c.Addr && existing.Port == c.Port && existing.Proto == c.Proto {
			return nil // 幂等：同一个候选重复上报不算错
		}
	}
	session.candidates = append(session.candidates, c)
	return nil
}

func (r *registry) Relay(ctx context.Context, sid SessionID) (RelayGrant, error) {
	if err := ctxError(ctx); err != nil {
		return RelayGrant{}, err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return RelayGrant{}, newError(protocol.ErrorInternal, "registry 已关闭")
	}
	session, ok := r.sessions[sid]
	if !ok {
		return RelayGrant{}, newError(protocol.ErrorDeviceOffline, "会话 %s 不存在", sid)
	}

	now := r.opts.Now()
	token, err := relayToken(r.opts.Rand)
	if err != nil {
		return RelayGrant{}, newError(protocol.ErrorInternal, "中继令牌生成失败：%v", err)
	}
	grant := RelayGrant{
		Addr:      session.device.String() + ".relay.nycdesk",
		Port:      relayPlaceholderPort,
		Token:     token,
		ExpiresAt: now.Add(defaultPairCodeTTL),
	}
	session.grant = grant
	return grant, nil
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
	// 配对码节流表同样要清理：不加这一步，随机码洪泛（每个码一条记录）
	// 会让节流表变成内存放大面——它恰恰是攻击者最容易触发的路径。
	_ = r.codeGuard.sweep(now)
	return removed
}

func (r *registry) Close() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.closed = true
	return nil
}
