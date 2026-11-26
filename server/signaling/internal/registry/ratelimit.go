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
type ipLimiter struct {
	mu       sync.Mutex
	failures map[string]*failureWindow
	max      int
	window   time.Duration
}

type failureWindow struct {
	count int
	start time.Time
}

func newIPLimiter(max int, window time.Duration) *ipLimiter {
	return &ipLimiter{failures: make(map[string]*failureWindow), max: max, window: window}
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
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[limiterKey(addr)]
	if !ok {
		return true, 0
	}
	elapsed := now.Sub(window.start)
	if elapsed >= l.window {
		delete(l.failures, limiterKey(addr))
		return true, 0
	}
	if window.count < l.max {
		return true, 0
	}
	return false, l.window - elapsed
}

// fail 记一次失败。
func (l *ipLimiter) fail(addr string, now time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	key := limiterKey(addr)
	window, ok := l.failures[key]
	if !ok || now.Sub(window.start) >= l.window {
		l.failures[key] = &failureWindow{count: 1, start: now}
		return
	}
	window.count++
}

// success 清空该地址的失败记录。
func (l *ipLimiter) success(addr string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.failures, limiterKey(addr))
}
