package registry

import (
	"sync"
	"time"
)

// ipLimiter 按来源地址限制「配对码尝试失败」的次数。
//
// 为什么只计失败：正常用户第一次就查成功了，不该被限；暴力枚举配对码的特征是
// 「同一个地址连续失败」。窗口起点固定在窗口内第一次失败的时刻，不做滑动窗口 ——
// P0 的目标是挡住脚本扫码，不是精确流量整形。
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

// allow 报告当前是否允许再尝试；不允许时给出建议的重试等待。
func (l *ipLimiter) allow(addr string, now time.Time) (bool, time.Duration) {
	if addr == "" {
		return true, 0 // 没有来源信息（本地脚本）就不限，避免误伤测试
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[addr]
	if !ok {
		return true, 0
	}
	elapsed := now.Sub(window.start)
	if elapsed >= l.window {
		delete(l.failures, addr)
		return true, 0
	}
	if window.count < l.max {
		return true, 0
	}
	return false, l.window - elapsed
}

// fail 记一次失败。
func (l *ipLimiter) fail(addr string, now time.Time) {
	if addr == "" {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	window, ok := l.failures[addr]
	if !ok || now.Sub(window.start) >= l.window {
		l.failures[addr] = &failureWindow{count: 1, start: now}
		return
	}
	window.count++
}

// success 清空该地址的失败记录。
func (l *ipLimiter) success(addr string) {
	if addr == "" {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.failures, addr)
}
