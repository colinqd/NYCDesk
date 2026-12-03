package registry

import (
	"fmt"
	"sync"
	"time"

	"nycdesk/signaling/internal/protocol"
)

// 单码尝试节流参数（默认值）与推导。
//
// 威胁模型：码的空间由用户选的码形决定 —— 新码 8 位、32 个字符（2^40），
// 旧码 6 位十进制（10^6，迁移期仍在用，所以防护必须按**较小**的那个空间算）。
// 攻击者能做的是「猜码」——猜中就能拿到该设备的候选地址，并把它当作 SRP 口令。
// 防护分两层（本文件负责第一层）：
//
//	单码：同一配对码累计 5 次失败 → 该码锁定 10 分钟（锁定期间码表里那条被删，
//	      重新注册才会换回来）。键是**规范化后**的码（NormalizePairCode）：
//	      否则 ABCD-1234 / abcd1234 各算一个键，同一张码的尝试次数被输入写法放大。
//	      ⇒ 对**某个存活码**的猜中概率上限：旧码 5/10^6 = 5×10⁻⁶，新码 5/2^40 ≈ 5×10⁻¹²。
//	单 IP：沿用 ipLimiter（默认 10 次/分钟，可 --max-fail-per-ip / --fail-window 收紧）。
//	      ⇒ 一个 IP 在 10 分钟窗口内最多 100 次尝试，命中「任一存活码」的概率 = 100 × 单码概率。
//	两者叠加：真正的门是单码锁定 + 一个码同时只属于一台在线被控端（PAIR_CODE_TAKEN）；
//	码的位数只决定「单码概率」这个乘数的量级，下限由旧码的 10^6 兜住。
//
// 为什么锁定后**同时销毁该码**：锁定但不销毁时，攻击者可以用 5 次尝试/10 分钟的
// 节奏慢慢磨一个码（看起来安全），而锁定时长与重试窗口都是可配的（运维常见操作），
// 一旦调长这个"慢磨"就会被放大。销毁语义把风险固定成"这个码废了"——
// 用户重新注册即可恢复（注册不看节流器），或换一个码；前者是免费且即时的，代价可接受。
//
// 为什么 addr == "" 也计入：早先这里与 ipLimiter 一起豁免空地址（"本机脚本/单测
// 不参与节流"），但来源地址在 wire 上是客户端自填字段，Android 客户端至今发空串 ——
// 空地址豁免因此不是方便测试的旁路，而是**对所有人开放的无限制通道**（P0-1）。
// 单码锁定的键是配对码本身，本来也不依赖来源地址，所以空地址对单码维度毫无意义。
// 需要隔离变量的用例改用显式来源地址或调大 MaxFailPerIP（见 hardening_test.go）。
const (
	// DefaultMaxAttemptsPerCode 单个配对码允许的失败尝试次数。
	DefaultMaxAttemptsPerCode = 5
	// DefaultCodeLock 达上限后的锁定时长。
	DefaultCodeLock = 10 * time.Minute
	// defaultCodeGuardEntries 同时跟踪的码数量上限（防内存放大：随机码洪泛）。
	defaultCodeGuardEntries = 4096
)

// attemptEntry 一个配对码的失败计数与锁定状态。
type attemptEntry struct {
	fails       int
	lockedUntil time.Time
	updated     time.Time
}

// codeAttemptGuard 按配对码维度的失败节流器。
//
// 与 ipLimiter 的关系：**扩展而不是替代**。ipLimiter 回答「这个来源地址是不是
// 已经失败太多次」，本类型回答「这个码是不是已经被反复猜过」。
// 两者都允许时才会真正去查表——顺序在 Lookup 里固定（先码后 IP，
// 因为码锁定是更强的信号，且它的 retry_after 更准）。
type codeAttemptGuard struct {
	mu         sync.Mutex
	entries    map[PairCode]*attemptEntry
	max        int
	lockFor    time.Duration
	staleAfter time.Duration
	maxEntries int
}

// newCodeAttemptGuard 构造节流器，补齐默认值。
func newCodeAttemptGuard(max int, lockFor time.Duration) *codeAttemptGuard {
	if max <= 0 {
		max = DefaultMaxAttemptsPerCode
	}
	if lockFor <= 0 {
		lockFor = DefaultCodeLock
	}
	return &codeAttemptGuard{
		entries:    make(map[PairCode]*attemptEntry),
		max:        max,
		lockFor:    lockFor,
		staleAfter: lockFor,
		maxEntries: defaultCodeGuardEntries,
	}
}

// allow 报告 (addr, code) 是否还能尝试；不能时给出建议等待时长。
func (g *codeAttemptGuard) allow(addr string, code PairCode, now time.Time) (bool, time.Duration) {
	if code == "" {
		return true, 0 // 没有码就无从「猜同一个码」；空来源地址照常计入（见文件头注释）
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	entry, ok := g.entries[code]
	if !ok {
		return true, 0
	}
	if entry.lockedUntil.After(now) {
		return false, entry.lockedUntil.Sub(now)
	}
	// 锁已过 / 记录已陈旧：整条作废，等价于新一轮计数。
	if !entry.lockedUntil.IsZero() || now.Sub(entry.updated) >= g.staleAfter {
		delete(g.entries, code)
	}
	return true, 0
}

// fail 记一次失败；达到上限时进入锁定。
func (g *codeAttemptGuard) fail(addr string, code PairCode, now time.Time) {
	if code == "" {
		return // 空来源地址照常计入（见文件头注释）
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	entry, ok := g.entries[code]
	if !ok {
		g.reserveLocked(now)
		entry = &attemptEntry{}
		g.entries[code] = entry
	}
	if entry.lockedUntil.After(now) {
		return // 锁定期间不累加（否则 lock 会无限延长，变成"永久封禁"）
	}
	if !entry.lockedUntil.IsZero() || now.Sub(entry.updated) >= g.staleAfter {
		entry.fails = 0
		entry.lockedUntil = time.Time{}
	}
	entry.fails++
	entry.updated = now
	if entry.fails >= g.max {
		entry.lockedUntil = now.Add(g.lockFor)
		entry.fails = 0 // 锁定期间不再累加，解锁后重新计数
	}
}

// reset 在配对码被成功消费时清掉记录（成功之后该码本来就已经销毁）。
func (g *codeAttemptGuard) reset(code PairCode) {
	g.mu.Lock()
	defer g.mu.Unlock()
	delete(g.entries, code)
}

// sweep 清理过期记录；返回删除条数（registry.Sweep 会带出日志）。
func (g *codeAttemptGuard) sweep(now time.Time) int {
	g.mu.Lock()
	defer g.mu.Unlock()
	removed := 0
	for code, entry := range g.entries {
		if entry.lockedUntil.After(now) {
			continue // 仍在锁定中：保留，否则锁会被 sweep 提前解除
		}
		if now.Sub(entry.updated) >= g.staleAfter {
			delete(g.entries, code)
			removed++
		}
	}
	return removed
}

// reserveLocked 在新增记录前腾空间（同 ReplayGuard 的理由：淘汰而不是拒绝）。
func (g *codeAttemptGuard) reserveLocked(now time.Time) {
	if len(g.entries) < g.maxEntries {
		return
	}
	var oldestCode PairCode
	var oldestAt time.Time
	for code, entry := range g.entries {
		if entry.lockedUntil.After(now) {
			continue // 不淘汰仍在锁定的记录
		}
		if oldestCode == "" || entry.updated.Before(oldestAt) {
			oldestCode, oldestAt = code, entry.updated
		}
	}
	if oldestCode != "" {
		delete(g.entries, oldestCode)
	}
}

// Len 当前跟踪的码数量（单测/指标用）。
func (g *codeAttemptGuard) Len() int {
	g.mu.Lock()
	defer g.mu.Unlock()
	return len(g.entries)
}

// lockedFor 报告某个码的剩余锁定时间（0 表示未锁定）。用于错误信息与测试。
func (g *codeAttemptGuard) lockedFor(code PairCode, now time.Time) time.Duration {
	g.mu.Lock()
	defer g.mu.Unlock()
	entry, ok := g.entries[code]
	if !ok || !entry.lockedUntil.After(now) {
		return 0
	}
	return entry.lockedUntil.Sub(now)
}

// maxAttemptsPerCode 生效的单码尝试上限（0 → 默认值）。
//
// 放在 Options 上而不是散在 Lookup 里：error message 与节流器必须用**同一个**
// 数字，否则日志写"上限 5 次"而实际按 10 次拦，运维会怀疑节流器坏了。
func (o Options) maxAttemptsPerCode() int {
	if o.MaxAttemptsPerCode > 0 {
		return o.MaxAttemptsPerCode
	}
	return DefaultMaxAttemptsPerCode
}

// codeLockDuration 生效的单码锁定时长（0 → 默认值）。
func (o Options) codeLockDuration() time.Duration {
	if o.CodeLock > 0 {
		return o.CodeLock
	}
	return DefaultCodeLock
}

// rateLimitedError 构造统一的 RATE_LIMITED 错误（retry_after_ms 必须非零）。
func rateLimitedError(reason string, retryAfter time.Duration) *Error {
	if retryAfter <= 0 {
		// 兜底：协议要求 RATE_LIMITED 带非零 retry_after_ms（P1-11 已写死语义），
		// 这里保证即使上游算错也不会回 0。
		retryAfter = time.Second
	}
	return &Error{
		Code:       protocol.ErrorRateLimited,
		Msg:        fmt.Sprintf("%s（建议 %s 后重试）", reason, retryAfter.Round(time.Millisecond)),
		RetryAfter: retryAfter,
	}
}
