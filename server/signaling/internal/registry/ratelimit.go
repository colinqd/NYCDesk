package registry

import (
	"net"
	"sync"
	"time"
)

// ipLimiter 按来源地址限制「配对码尝试失败」的次数。
//
// 为什么只计失败：正常用户第一次就查成功了，不该被限；暴力枚举配对码的特征是
// 「同一个地址连续失败」。窗口起点固定在窗口内第一次失败的时刻，不做滑动窗口 ——
// P0 的目标是挡住脚本扫码，不是精确流量整形。
//
// 键必须是**服务器观测到的**连接来源，不能是 wire 上的 requester_addr：
// 那是客户端自填字段（Android 客户端至今发空串），拿它做键等于把限流开关交给攻击者
// （见 reports/NYCDesk-代码审查与优化建议-2026-11-26.md P0-1）。
//
// 有上界：键是「每来一个新来源就多一条」，攻击者换址洪泛就是无鉴权的内存放大
// （实测 20 万次换址 → 20 万条目、堆 +17.9 MB）。同包的 codeAttemptGuard 早已有
// 4096 上界与惰性淘汰，这里补齐同一套写法：达上限时先扫掉过期窗口，仍满就淘汰
// 最早的那个窗口（淘汰而不是拒绝：拒绝会让洪泛顺手把正常用户挡在门外）。
type ipLimiter struct {
	mu         sync.Mutex
	failures   map[string]*failureWindow
	max        int
	window     time.Duration
	maxEntries int
}

type failureWindow struct {
	count int
	start time.Time
}

func newIPLimiter(max int, window time.Duration, maxEntries int) *ipLimiter {
	return &ipLimiter{
		failures:   make(map[string]*failureWindow),
		max:        max,
		window:     window,
		maxEntries: maxEntries,
	}
}

// limiterKey 把来源地址归一成「不带端口的主机」。
//
// 为什么不能带端口：同一台机器的每次 TCP 重连源端口都不同，带端口的键等于
// 「每重连一次就送一个全新的桶」，攻击者只要每次失败后新建连接就能整段绕过限流。
//
// 空地址不豁免：它和任何地址一样落在一个桶里（通常只有本机脚本/单例会给出空地址）。
// 早先「空地址不限制」的写法是为了不误伤并发用例，但它同时也是 P0-1 的第二个入口 ——
// 客户端只要发空串就不计数。用例改用固定地址即可，安全特性不能为测试让步。
func limiterKey(addr string) string {
	if host, _, err := net.SplitHostPort(addr); err == nil && host != "" {
		return host
	}
	return addr
}

// allow 报告当前是否允许再尝试；不允许时给出建议的重试等待。
func (l *ipLimiter) allow(addr string, now time.Time) (bool, time.Duration) {
	// max <= 0 = 关闭限流（联调开关）。判定放在最前面、且 fail 也据此不记账：
	// "关掉"如果只是不拦截而照旧计数，等于关了一半 —— 内存照涨，而且打开开关的瞬间
	// 会把调试期间的失败一次性兑现成封禁。
	if l.max <= 0 {
		return true, 0
	}
	key := limiterKey(addr)
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[key]
	if !ok {
		return true, 0
	}
	elapsed := now.Sub(window.start)
	if elapsed >= l.window {
		delete(l.failures, key)
		return true, 0
	}
	if window.count < l.max {
		return true, 0
	}
	return false, l.window - elapsed
}

// hit 记一次尝试并报告是否仍在窗口配额内（用于 register 这类「每次调用都计数」的限流）。
//
// 与 allow/fail 的区别：allow 只读、fail 另记一次失败；hit 把「检查 + 计数」放在
// 同一把锁里，避免并发注册在检查与计数之间多挤进来几次。
func (l *ipLimiter) hit(addr string, now time.Time) (bool, time.Duration) {
	if l.max <= 0 {
		return true, 0
	}
	key := limiterKey(addr)
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[key]
	if !ok {
		l.reserveLocked(now)
		l.failures[key] = &failureWindow{count: 1, start: now}
		return true, 0
	}
	elapsed := now.Sub(window.start)
	if elapsed >= l.window {
		window.count = 1
		window.start = now
		return true, 0
	}
	if window.count >= l.max {
		return false, l.window - elapsed
	}
	window.count++
	return true, 0
}

// fail 记一次失败。
func (l *ipLimiter) fail(addr string, now time.Time) {
	if l.max <= 0 {
		return
	}
	key := limiterKey(addr)
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[key]
	if !ok {
		l.reserveLocked(now)
		l.failures[key] = &failureWindow{count: 1, start: now}
		return
	}
	if now.Sub(window.start) >= l.window {
		window.count = 1
		window.start = now
		return
	}
	window.count++
}

// success 清空该地址的失败记录。
func (l *ipLimiter) success(addr string) {
	key := limiterKey(addr)
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.failures, key)
}

// sweep 清理已过窗口的记录；返回删除条数（registry.Sweep 会带出日志）。
//
// 惰性 sweep 只在「已满」时救急，长跑进程仍需要这条定期清扫，
// 否则全站安静下来之后表里会一直躺着过期条目（每个新来源洪泛期都要先撞上限）。
func (l *ipLimiter) sweep(now time.Time) int {
	l.mu.Lock()
	defer l.mu.Unlock()
	removed := 0
	for key, window := range l.failures {
		if now.Sub(window.start) >= l.window {
			delete(l.failures, key)
			removed++
		}
	}
	return removed
}

// reserveLocked 在新增条目之前腾出空间。调用方必须持锁。
func (l *ipLimiter) reserveLocked(now time.Time) {
	if len(l.failures) < l.maxEntries {
		return
	}
	// 先扫过期：洪泛场景里绝大部分条目早已出窗，一次 O(n) 比逐条淘汰便宜得多。
	for key, window := range l.failures {
		if now.Sub(window.start) >= l.window {
			delete(l.failures, key)
		}
	}
	if len(l.failures) < l.maxEntries {
		return
	}
	// 仍然满：淘汰窗口起点最早的一条。丢的是「最久没有新失败的地址」，
	// 与 codeAttemptGuard 的取舍一致（淘汰最陈旧记录，而不是拒绝新请求）。
	var oldestKey string
	var oldestStart time.Time
	for key, window := range l.failures {
		if oldestKey == "" || window.start.Before(oldestStart) {
			oldestKey, oldestStart = key, window.start
		}
	}
	if oldestKey != "" {
		delete(l.failures, oldestKey)
	}
}

// Len 当前跟踪的来源地址数量（单测/指标用）。
func (l *ipLimiter) Len() int {
	l.mu.Lock()
	defer l.mu.Unlock()
	return len(l.failures)
}
