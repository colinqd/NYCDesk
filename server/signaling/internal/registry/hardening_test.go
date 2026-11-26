package registry

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
)

// 配对码硬化（P1-1）的测试。
//
// 与既有用例的关系：`registry_test.go` / `test/qa` 覆盖的是**原有语义**
// （TTL、一次性、限流窗口、并发一胜）；本文件只覆盖**新增的硬化行为**，
// 两者不重叠。
//
// 三条断言口径（不依赖时序）：
//  1. 行为断言：达上限后回 RATE_LIMITED 且 retry_after 非零；
//  2. 等价断言：三种"不可用"的配对码给出**完全相同**的 (code, message, retry)；
//  3. 结构断言（白盒）：常量时间复核真的在跑——篡改设备侧的码必须导致查找失败。

// errorTuple 一次失败的"可观测三元组"（wire 上能看到的全部信息）。
type errorTuple struct {
	code    string
	message string
	retry   time.Duration
}

func tupleOf(t *testing.T, err error) errorTuple {
	t.Helper()
	if err == nil {
		t.Fatal("期望失败，实际成功")
	}
	var regErr *Error
	if !errors.As(err, &regErr) {
		t.Fatalf("错误不是 *registry.Error：%T", err)
	}
	return errorTuple{code: string(regErr.Code), message: regErr.Msg, retry: regErr.RetryAfter}
}

// TestLookupPerCodeLimitAppliesToRepeatedSameValue 覆盖「同一个码值的重复尝试」上限。
//
// 作用域必须说清楚（否则会被误读成"能防住 10^6 空间扫描"）：
//   - 本用例证明的是**同一个码值**被反复尝试时会被锁定（换码值不再受限）；
//   - "换码扫描"由 ipLimiter 承担（10 次/分钟默认值）；
//   - 6 位空间的完整推导见 codeguard.go 头部注释与 reports/p1-1-tls.md §3。
//
// 攻击者视角的价值：分布式爆破**某一个特定码**时，5 次失败后该值即被锁，
// 攻击者无法靠"换 IP 继续怼同一个值"绕过总量上限。
func TestLookupPerCodeLimitAppliesToRepeatedSameValue(t *testing.T) {
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.MaxAttemptsPerCode = 3
		o.CodeLock = time.Minute
		o.MaxFailPerIP = 1000 // 隔离变量：本用例只关心单码节流
		o.FailWindow = time.Hour
	})
	ctx := context.Background()
	const guessed = "000000"

	// 阈值内的 3 次失败：仍然回 PAIR_CODE_INVALID（不能说"你猜的这个码存在"）。
	// 每次都换来源地址，证明计数是**按码**而不是按 IP 累积的。
	for attempt := 1; attempt <= 3; attempt++ {
		_, err := reg.Lookup(ctx, LookupRequest{
			Code:       guessed,
			RemoteAddr: fmt.Sprintf("203.0.113.%d:5555", attempt+10),
		})
		if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次失败错误码 = %s，期望 PAIR_CODE_INVALID", attempt, got)
		}
	}

	// 第 4 次（同一个码值）：必须被锁，且给出非零 retry_after。
	_, err := reg.Lookup(ctx, LookupRequest{Code: guessed, RemoteAddr: "198.51.100.99:1"})
	limited := tupleOf(t, err)
	if limited.code != string(protocol.ErrorRateLimited) {
		t.Fatalf("同一码值达上限后错误码 = %s，期望 RATE_LIMITED", limited.code)
	}
	if limited.retry <= 0 {
		t.Fatal("RATE_LIMITED 必须带非零 retry_after（协议 P1-11 语义）")
	}

	// 换一个码值：不受该码锁定影响（锁定范围极窄，不会误伤整个 space）。
	_, err = reg.Lookup(ctx, LookupRequest{Code: "000001", RemoteAddr: "198.51.100.99:2"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("不同码值应回 PAIR_CODE_INVALID，实际 %s", got)
	}

	// 合法设备的码不受影响：真实用户必须能连上。
	reply := registerDevice(t, reg, "dev-innocent")
	if _, lookupErr := reg.Lookup(ctx, LookupRequest{Code: reply.PairCode, RemoteAddr: "198.51.100.100:1"}); lookupErr != nil {
		t.Fatalf("合法配对码被误伤：%v", lookupErr)
	}
}

// TestLookupExpiredCodeIsDestroyedAndLocked 覆盖"已过期但尚未清理的码"这条路径。
//
// 这条路径是最容易泄漏信息的地方：码已过期但仍在 r.codes 里时，
// 攻击者能拿到 PAIR_CODE_EXPIRED（= "这个码存在过"）。硬化后的行为：
// 第一次命中过期就把码删除，并计入单码失败；继续探同一个值得 RATE_LIMITED。
func TestLookupExpiredCodeIsDestroyedAndLocked(t *testing.T) {
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.PairCodeTTL = time.Minute
		o.MaxAttemptsPerCode = 2
		o.CodeLock = time.Hour
		o.MaxFailPerIP = 1000
		o.FailWindow = time.Hour
	})
	ctx := context.Background()
	reply := registerDevice(t, reg, "dev-expired")
	clock.Advance(2 * time.Minute) // 过期

	_, err := reg.Lookup(ctx, LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.30:1"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeExpired) {
		t.Fatalf("过期的码应回 PAIR_CODE_EXPIRED，实际 %s", got)
	}
	// 码已被删除：第二次探测只能拿到统一文案的 PAIR_CODE_INVALID。
	_, err = reg.Lookup(ctx, LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.30:2"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("过期码第二次探测应回 PAIR_CODE_INVALID，实际 %s", got)
	}
	// 达到单码上限后转为限流（此时码已不存在，锁定的是这个值）。
	_, err = reg.Lookup(ctx, LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.30:3"})
	if got := tupleOf(t, err).code; got != string(protocol.ErrorRateLimited) {
		t.Fatalf("反复探测同一个已销毁的码值应被限流，实际 %s", got)
	}
}

// TestLookupLockDoesNotLeakAcrossRequests 证明单码锁定不会误伤其他码/其他来源。
func TestLookupLockDoesNotLeakAcrossRequests(t *testing.T) {
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.MaxAttemptsPerCode = 2
		o.CodeLock = time.Hour
		o.MaxFailPerIP = 1000
		o.FailWindow = time.Hour
	})
	ctx := context.Background()
	const attacker = "203.0.113.11:6666"
	const guessed = "000002"
	for attempt := 0; attempt < 2; attempt++ {
		_, _ = reg.Lookup(ctx, LookupRequest{Code: guessed, RemoteAddr: attacker})
	}
	// attacker 对同一个值已被锁：继续猜这个值必须 RATE_LIMITED。
	if _, err := reg.Lookup(ctx, LookupRequest{Code: guessed, RemoteAddr: attacker}); tupleOf(t, err).code != string(protocol.ErrorRateLimited) {
		t.Fatal("同一码值达上限后应持续被限流")
	}
	// 换一个码值：不受单码锁定影响（这就是"范围极窄"的证据）。
	if _, err := reg.Lookup(ctx, LookupRequest{Code: "000003", RemoteAddr: attacker}); tupleOf(t, err).code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatal("不同码值不应被单码锁定影响")
	}
	// 另一个合法用户不受影响。
	reply := registerDevice(t, reg, "dev-innocent-2")
	lookup, err := reg.Lookup(ctx, LookupRequest{Code: reply.PairCode, RemoteAddr: "198.51.100.8:1"})
	if err != nil {
		t.Fatalf("合法用户被误伤：%v", err)
	}
	if lookup.Device.ID != "dev-innocent-2" {
		t.Fatalf("查到的设备不对：%s", lookup.Device.ID)
	}
}

// TestLookupUnusableCodeErrorsAreIndistinguishable 是"不泄漏码是否存在"的行为断言。
func TestLookupUnusableCodeErrorsAreIndistinguishable(t *testing.T) {
	ctx := context.Background()

	// 场景 1：码根本不存在。
	regUnknown, _ := newTestRegistry(t, nil)
	_, unknownErr := regUnknown.Lookup(ctx, LookupRequest{Code: "000000", RemoteAddr: "203.0.113.12:1"})

	// 场景 2：码已经被用过（一次性）。
	regUsed, _ := newTestRegistry(t, nil)
	usedReply := registerDevice(t, regUsed, "dev-used")
	if _, err := regUsed.Lookup(ctx, LookupRequest{Code: usedReply.PairCode, RemoteAddr: "203.0.113.12:2"}); err != nil {
		t.Fatalf("首次查询应成功：%v", err)
	}
	_, usedErr := regUsed.Lookup(ctx, LookupRequest{Code: usedReply.PairCode, RemoteAddr: "203.0.113.12:3"})

	// 场景 3：码还在，但设备已被心跳清理（白盒构造：公开 API 会连码一起删掉）。
	regOffline, _ := newTestRegistry(t, nil)
	offlineReply := registerDevice(t, regOffline, "dev-offline")
	concrete, ok := regOffline.(*registry)
	if !ok {
		t.Fatalf("newTestRegistry 应返回 *registry，实际 %T", regOffline)
	}
	concrete.mu.Lock()
	delete(concrete.devices, DeviceID("dev-offline"))
	concrete.mu.Unlock()
	_, offlineErr := regOffline.Lookup(ctx, LookupRequest{Code: offlineReply.PairCode, RemoteAddr: "203.0.113.12:4"})

	unknown := tupleOf(t, unknownErr)
	used := tupleOf(t, usedErr)
	offline := tupleOf(t, offlineErr)

	if unknown != used || unknown != offline {
		t.Fatalf("三种不可用情形必须完全不可区分：\n 不存在 = %+v\n 已使用 = %+v\n 已离线 = %+v", unknown, used, offline)
	}
	if unknown.code != string(protocol.ErrorPairCodeInvalid) {
		t.Fatalf("统一错误码应为 PAIR_CODE_INVALID，实际 %s", unknown.code)
	}
	if unknown.retry != 0 {
		t.Fatalf("不可用情形不应带 retry_after（那会给出额外信息），实际 %v", unknown.retry)
	}
}

// TestLookupWithEmptyRemoteAddrIsThrottled 是 P0-1 的回归断言（本条用例原来是反过来的）。
//
// 改判理由：来源地址在 wire 上是客户端自填字段（lookup.requester_addr），Android 客户端
// 至今发空串，服务端从不覆盖。于是「空地址不计入」不是方便测试的旁路，而是对所有人
// 开放的无限制通道：单连接 300 次错误查询一次都没被限。原用例把这条漏洞写成了纪律。
//
// 原注释担心的 100 goroutine 并发用例确实会因此被自己限流 —— 解法是给每个 goroutine
// 一个**固定来源地址**（test/qa 已照此改），而不是让安全特性为测试让步。
func TestLookupWithEmptyRemoteAddrIsThrottled(t *testing.T) {
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.MaxFailPerIP = 3
		o.FailWindow = time.Minute
	})
	ctx := context.Background()

	// 同一连接（空来源地址）连续失败 3 次：逐次都还是 PAIR_CODE_INVALID。
	for attempt := 1; attempt <= 3; attempt++ {
		_, err := reg.Lookup(ctx, LookupRequest{Code: "000000"})
		if got := tupleOf(t, err).code; got != string(protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次空地址查询错误码 = %s，期望 PAIR_CODE_INVALID", attempt, got)
		}
	}
	// 第 4 次：必须 RATE_LIMITED，且带非零 retry_after。
	_, err := reg.Lookup(ctx, LookupRequest{Code: "000000"})
	limited := tupleOf(t, err)
	if limited.code != string(protocol.ErrorRateLimited) {
		t.Fatalf("空地址连续失败 3 次后错误码 = %s，期望 RATE_LIMITED", limited.code)
	}
	if limited.retry <= 0 {
		t.Fatal("RATE_LIMITED 必须带非零 retry_after（协议 P1-11 语义）")
	}
}

// TestIpLimiterIgnoresSourcePort 保证「换源端口不能换桶」。
//
// 同一台机器的每次 TCP 重连源端口都不同。若限流键带端口，攻击者只要每次失败后
// 新建连接就能整段绕过按 IP 的限流 —— 那正是 P0-1 的另一半。
func TestIpLimiterIgnoresSourcePort(t *testing.T) {
	limiter := newIPLimiter(2, time.Minute, defaultMaxFailPerIPEntries)
	base := time.Unix(1700000000, 0)
	limiter.fail("198.51.100.7:1000", base)
	limiter.fail("198.51.100.7:2000", base.Add(time.Second))

	if allowed, _ := limiter.allow("198.51.100.7:3000", base.Add(2*time.Second)); allowed {
		t.Fatal("换成新源端口后重新获得尝试次数：限流键里带了端口")
	}
	// 另一台主机不受影响。
	if allowed, _ := limiter.allow("198.51.100.8:3000", base.Add(2*time.Second)); !allowed {
		t.Fatal("另一台主机被误伤")
	}
}

// TestIpLimiterCapsEntriesUnderAddressFlood 是 P0-2 的回归断言。
//
// 限流键来自连接来源地址，攻击者每失败一次换一个地址，表就多一条 —— 没有上界时
// 实测 20 万次换址换来 20 万条目（堆 +17.9 MB）。这里换 2 万次地址，
// 断言条目数始终被上界压住（而不是随请求线性增长）。
func TestIpLimiterCapsEntriesUnderAddressFlood(t *testing.T) {
	const (
		capEntries = 1024
		requests   = 20000
	)
	limiter := newIPLimiter(3, time.Minute, capEntries)
	base := time.Unix(1700000000, 0)

	for index := 0; index < requests; index++ {
		// 每个请求一个全新地址（同一时刻，窗口不会自然过期，只能靠淘汰）。
		addr := fmt.Sprintf("%d.%d.%d.%d:2000",
			10+index>>16&0xFF, index>>8&0xFF, index&0xFF, index%251)
		limiter.fail(addr, base)
		if size := limiter.Len(); size > capEntries {
			t.Fatalf("第 %d 次换址后条目数 = %d，超过上界 %d", index+1, size, capEntries)
		}
	}
	if size := limiter.Len(); size != capEntries {
		t.Fatalf("洪泛结束后条目数 = %d，期望恰好顶到上界 %d", size, capEntries)
	}
}

// TestIpLimiterSweepDropsExpiredWindows 保证惰性淘汰之外还有定期清扫：
// 全站安静下来之后，过期条目不能一直躺在表里占着上界。
func TestIpLimiterSweepDropsExpiredWindows(t *testing.T) {
	limiter := newIPLimiter(2, time.Minute, 4)
	base := time.Unix(1700000000, 0)
	for index := 0; index < 4; index++ {
		limiter.fail(fmt.Sprintf("203.0.113.%d:1000", index), base)
	}
	if removed := limiter.sweep(base.Add(30 * time.Second)); removed != 0 {
		t.Fatalf("窗口内的记录被清扫了 %d 条", removed)
	}
	if removed := limiter.sweep(base.Add(2 * time.Minute)); removed != 4 {
		t.Fatalf("过期后清扫 %d 条，期望 4 条", removed)
	}
	if size := limiter.Len(); size != 0 {
		t.Fatalf("清扫后仍有 %d 条", size)
	}
}

// TestConcurrentLookupStillExactlyOneWinnerWithThrottle 是并发一次性的回归断言。
//
// 与 `test/qa` 的同类用例的差别：这里每个 goroutine 带**不同来源地址**，
// 因此单码节流会真的生效。断言放宽为"恰好一胜 + 余者皆失败（INVALID 或 RATE_LIMITED）"，
// 但"恰好一胜"必须严格成立——一次性语义不能被节流器改坏。
func TestConcurrentLookupStillExactlyOneWinnerWithThrottle(t *testing.T) {
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.MaxAttemptsPerCode = 5
		o.CodeLock = time.Minute
		o.MaxFailPerIP = 1000
		o.FailWindow = time.Hour
	})
	ctx := context.Background()
	reply := registerDevice(t, reg, "dev-race-throttle")

	const workers = 40
	var waitGroup sync.WaitGroup
	var mu sync.Mutex
	wins := 0
	invalid := 0
	limited := 0
	var other []string
	start := make(chan struct{})
	for index := 0; index < workers; index++ {
		waitGroup.Add(1)
		go func(worker int) {
			defer waitGroup.Done()
			<-start
			_, err := reg.Lookup(ctx, LookupRequest{
				Code:       reply.PairCode,
				RemoteAddr: fmt.Sprintf("198.51.100.%d:1000", worker+1),
			})
			mu.Lock()
			defer mu.Unlock()
			switch {
			case err == nil:
				wins++
			case errors.Is(err, protocol.ErrorPairCodeInvalid):
				invalid++
			case errors.Is(err, protocol.ErrorRateLimited):
				limited++
			default:
				other = append(other, err.Error())
			}
		}(index)
	}
	close(start)
	waitGroup.Wait()

	if wins != 1 {
		t.Fatalf("并发查询成功 %d 次，期望恰好 1 次（一次性被破坏）；other=%v", wins, other)
	}
	if invalid+limited != workers-1 {
		t.Fatalf("失败计数 %d+%d != %d；other=%v", invalid, limited, workers-1, other)
	}
	if len(other) != 0 {
		t.Fatalf("出现意料之外的错误：%v", other)
	}
}

// TestDeviceForCodeLockedRechecksStoredCode 是常量时间复核的**结构断言**（白盒）。
//
// 把设备侧的码改成另一个值（模拟"索引与值不一致"的任何未来写法），
// 查找必须失败。如果实现只做 `r.codes[code]` 的表命中 + 设备存在性判断，
// 这个用例会失败——那样就等于"值的比较"根本没发生。
func TestDeviceForCodeLockedRechecksStoredCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-recheck")
	concrete, ok := reg.(*registry)
	if !ok {
		t.Fatalf("期望 *registry，实际 %T", reg)
	}

	concrete.mu.Lock()
	state := concrete.devices[DeviceID("dev-recheck")]
	state.code = PairCode("999999") // 制造不一致
	_, found := concrete.deviceForCodeLocked(reply.PairCode)
	concrete.mu.Unlock()
	if found {
		t.Fatal("索引与存储值不一致时必须判定为未找到（常量时间复核没有生效）")
	}

	// 设备已不存在时，悬空索引必须被顺手清理。
	concrete.mu.Lock()
	delete(concrete.devices, DeviceID("dev-recheck"))
	_, foundAgain := concrete.deviceForCodeLocked(reply.PairCode)
	_, stillIndexed := concrete.codes[reply.PairCode]
	concrete.mu.Unlock()
	if foundAgain {
		t.Fatal("设备不存在时必须判定为未找到")
	}
	if stillIndexed {
		t.Fatal("指向已删除设备的配对码索引必须被清理（否则会长期占用码空间）")
	}
}

// TestCodeGuardSweepAndEviction 保证节流表不会变成内存放大面。
func TestCodeGuardSweepAndEviction(t *testing.T) {
	guard := newCodeAttemptGuard(2, time.Minute)
	base := time.Date(2026, 3, 4, 5, 6, 7, 0, time.UTC)

	guard.fail("203.0.113.20:1", "000010", base)
	guard.fail("203.0.113.20:1", "000011", base)
	if guard.Len() != 2 {
		t.Fatalf("应跟踪 2 个码，实际 %d", guard.Len())
	}
	// 尚未陈旧：sweep 不删。
	if removed := guard.sweep(base.Add(30 * time.Second)); removed != 0 {
		t.Fatalf("未陈旧的记录不应被清理，实际删除 %d", removed)
	}
	// 超过 staleAfter（= lockFor）：全部清理。
	if removed := guard.sweep(base.Add(2 * time.Minute)); removed != 2 {
		t.Fatalf("陈旧记录应被清理，实际删除 %d", removed)
	}
	if guard.Len() != 0 {
		t.Fatalf("清理后应为空，实际 %d", guard.Len())
	}

	// 容量上限：插入超过 maxEntries 后长度必须被压住。
	small := newCodeAttemptGuard(2, time.Minute)
	small.maxEntries = 3
	for index := 0; index < 10; index++ {
		small.fail("203.0.113.21:1", PairCode(fmt.Sprintf("%06d", index)), base.Add(time.Duration(index)*time.Second))
	}
	if small.Len() > small.maxEntries {
		t.Fatalf("节流表超过上限 %d，实际 %d", small.maxEntries, small.Len())
	}
}

// TestCodeGuardLockIsNotExtendedByFurtherAttempts 保证锁定不会越猜越长。
func TestCodeGuardLockIsNotExtendedByFurtherAttempts(t *testing.T) {
	guard := newCodeAttemptGuard(2, time.Minute)
	base := time.Date(2026, 5, 6, 7, 8, 9, 0, time.UTC)
	const addr = "203.0.113.22:1"
	const code = PairCode("000020")

	guard.fail(addr, code, base)
	guard.fail(addr, code, base) // 达上限 → 锁定
	remaining := guard.lockedFor(code, base)
	if remaining != time.Minute {
		t.Fatalf("锁定时长 = %v，期望 1m", remaining)
	}
	// 锁定期间继续尝试：不得延长锁定（否则等于可以无限封禁合法用户的码）。
	for step := 1; step <= 5; step++ {
		at := base.Add(time.Duration(step) * 5 * time.Second)
		if allowed, retry := guard.allow(addr, code, at); allowed {
			t.Fatalf("锁定期间应拒绝，第 %d 次却放行", step)
		} else if retry <= 0 {
			t.Fatalf("锁定期间必须给出正的 retry_after，实际 %v", retry)
		}
		guard.fail(addr, code, at)
	}
	if got := guard.lockedFor(code, base.Add(20*time.Second)); got > time.Minute {
		t.Fatalf("锁定被延长到 %v（应恒为 1m）", got)
	}
	// 锁定到期后放行并重新计数。
	if allowed, _ := guard.allow(addr, code, base.Add(2*time.Minute)); !allowed {
		t.Fatal("锁定期满后应放行")
	}
}
