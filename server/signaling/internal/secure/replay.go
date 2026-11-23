package secure

import (
	"sync"
	"time"
)

// 重放窗口参数。64 位滑动窗口是 QUIC / IPsec 的经典取值：
//   - 窗口越大，能容忍的乱序越深，但内存与位运算成本固定为 64 位；
//   - 64 足以覆盖「一条 TCP 连接上几十条控制消息」的全部乱序场景。
const (
	// ReplayWindowBits 滑动窗口位宽。
	ReplayWindowBits = 64
	// DefaultReplayTTL 一条 key（通常是 session_id）的记录保留时长。
	// 超过 TTL 未更新的 key 视为「新连接」，可以重新从 seq 开始计数：
	// 跨连接重放由「重连必须重新 SRP + 新密钥」覆盖（见 P1-4 三层反重放表），
	// 因此这里不需要永久记忆。
	DefaultReplayTTL = 5 * time.Minute
	// DefaultReplayMaxKeys 同时跟踪的 key 上限（防内存放大）。
	DefaultReplayMaxKeys = 4096
)

// ReplayGuard 按 key 维度的「单调递增 + 64 位滑动窗口」去重器。
//
// 边界语义（每一条都有单测）：
//   - seq 比历史最高值大 → 接受，窗口左移，超出 64 的老位置自然丢弃；
//   - seq 落在窗口内且未见过 → 接受并置位；
//   - seq 落在窗口内且已见过 → **拒绝**（重复）；
//   - seq 落后窗口 64 以上 → 拒绝（太旧，无法判断是否重复 ⇒ 保守拒绝）；
//   - key 超过 TTL 未活动 → 记录清空，等价于新连接。
//
// 为什么把「太旧」判为拒绝而不是接受：控制消息（connect/candidate）重复执行的后果
// 是建立错误会话；宁可让对端重连（有明确错误码），也不能静默接受一个可能已重放的序号。
//
// 并发：内部一把锁。P1 的信令服务器是「一个 Registry 一把大锁」的同一口径
// （几百设备量级），不为此引入分片。
type ReplayGuard struct {
	// ttl / now 保持 P1-1 冻结签名里的字段名与含义（now 可注入，便于确定性单测）。
	ttl time.Duration
	now func() time.Time

	mu      sync.Mutex
	entries map[string]*replayEntry
	maxKeys int
}

// replayEntry 一个 key 的窗口状态：最高已见 seq + 位图（bit0 对应 highest 本身）。
type replayEntry struct {
	highest uint64
	bitmap  uint64
	updated time.Time
}

// ReplayGuard 的零值可用：Accept 内做惰性初始化（ttl=默认、now=time.Now）。
// 这样调用方不必记住构造函数，也不会因为忘了 New 而在 Accept 里 nil 解引用。
func (g *ReplayGuard) init() {
	if g.now == nil {
		g.now = time.Now
	}
	if g.ttl <= 0 {
		g.ttl = DefaultReplayTTL
	}
	if g.maxKeys <= 0 {
		g.maxKeys = DefaultReplayMaxKeys
	}
	if g.entries == nil {
		g.entries = make(map[string]*replayEntry)
	}
}

// NewReplayGuard 显式构造（推荐）：ttl<=0 用 DefaultReplayTTL，now 为 nil 用 time.Now。
func NewReplayGuard(ttl time.Duration, now func() time.Time) *ReplayGuard {
	guard := &ReplayGuard{ttl: ttl, now: now}
	guard.init()
	return guard
}

// Accept 报告 (key, seq) 是否可以接受（true = 首次出现，false = 重复/太旧）。
//
// 返回 false 的调用方应当**明确回错误码**而不是静默丢弃：静默丢弃会让
// 「客户端重发」变成「客户端永远等不到回包」这种最难查的故障。
func (g *ReplayGuard) Accept(key string, seq uint64) bool {
	g.init()
	if key == "" {
		return false // 无 key 无法定位窗口，保守拒绝（调用方必须先给出 session_id）
	}

	g.mu.Lock()
	defer g.mu.Unlock()
	now := g.now()

	entry, ok := g.entries[key]
	if ok && now.Sub(entry.updated) >= g.ttl {
		// TTL 到期：整条记录作废，等价于新连接从 seq 重新开始。
		delete(g.entries, key)
		entry, ok = nil, false
	}
	if !ok {
		g.reserveLocked(now)
		g.entries[key] = &replayEntry{highest: seq, bitmap: 1, updated: now}
		return true
	}

	entry.updated = now
	if seq > entry.highest {
		shift := seq - entry.highest
		if shift >= ReplayWindowBits {
			entry.bitmap = 1 // 整体滑出窗口，只有新 seq 这一位有效
		} else {
			entry.bitmap <<= shift
			entry.bitmap |= 1
		}
		entry.highest = seq
		return true
	}

	offset := entry.highest - seq
	if offset >= ReplayWindowBits {
		return false // 太旧
	}
	mask := uint64(1) << offset
	if entry.bitmap&mask != 0 {
		return false // 重复
	}
	entry.bitmap |= mask
	return true
}

// reserveLocked 在新增 key 前腾空间：先清 TTL 到期的，再不行就淘汰最久未活动的。
//
// 为什么淘汰而不是拒绝新 key：拒绝等于让攻击者用一个随机 key 列表把窗口表打满，
// 之后所有正常会话的控制消息都被判为「重放」——一次廉价的拒绝服务。
// 淘汰的代价只是「某个安静会话的窗口被重置」，它最多导致一条消息被重复判断一次。
func (g *ReplayGuard) reserveLocked(now time.Time) {
	if len(g.entries) < g.maxKeys {
		return
	}
	for key, entry := range g.entries {
		if now.Sub(entry.updated) >= g.ttl {
			delete(g.entries, key)
		}
	}
	if len(g.entries) < g.maxKeys {
		return
	}
	var oldestKey string
	var oldestAt time.Time
	for key, entry := range g.entries {
		if oldestKey == "" || entry.updated.Before(oldestAt) {
			oldestKey, oldestAt = key, entry.updated
		}
	}
	if oldestKey != "" {
		delete(g.entries, oldestKey)
	}
}

// Len 当前跟踪的 key 数量（单测与指标用）。
func (g *ReplayGuard) Len() int {
	g.mu.Lock()
	defer g.mu.Unlock()
	return len(g.entries)
}
