package registry

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/relaytoken"
)

// ---------------------------------------------------------------------------
// 测试夹具：可控时钟 + 确定性随机源（否则配对码过期/心跳超时只能靠 sleep）
// ---------------------------------------------------------------------------

type fakeClock struct {
	mu  sync.Mutex
	now time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{now: time.Date(2026, time.January, 1, 0, 0, 0, 0, time.UTC)}
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *fakeClock) Advance(delta time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(delta)
}

// testRelaySecret 是所有中继测试共用的密钥。它不是凭据（只在测试进程内），
// 但必须 ≥32 字节 —— 短密钥会在 New 里被拒，那会让每个用例都卡在启动期。
var testRelaySecret = bytes.Repeat([]byte{0x7C}, relaytoken.MinSecretBytes)

// withRelay 给 Options 打开中继授权（与生产同一套校验路径，只是地址是测试值）。
func withRelay(opts *Options) {
	opts.Relay = RelayOptions{
		Addr:   "relay.nycdesk.test",
		Port:   3002,
		Secret: testRelaySecret,
		TTL:    60 * time.Second,
	}
}

func newTestRegistry(t *testing.T, mutate func(*Options)) (Registry, *fakeClock) {
	t.Helper()
	clock := newFakeClock()
	options := Options{
		Now:  clock.Now,
		Rand: rand.New(rand.NewSource(20260101)),
	}
	if mutate != nil {
		mutate(&options)
	}
	reg, err := New(options)
	if err != nil {
		t.Fatalf("New 失败：%v", err)
	}
	t.Cleanup(func() { _ = reg.Close() })
	return reg, clock
}

// registeredDevice 测试侧的注册结果。
//
// 服务端不再回传配对码（rev 19：码由宿主自设、服务端也删掉了下发字段），
// 所以测试必须自己记着**发出去**的那个码。字段名与旧的 RegisterReply 保持一致，
// 用例不用改取值方式。
type registeredDevice struct {
	DeviceID DeviceID
	PairCode PairCode
}

// testPairCode 由设备标识派生一个稳定的 6 位码（同一设备每次得到同一个码）。
func testPairCode(id DeviceID) PairCode {
	sum := 0
	for _, r := range string(id) {
		sum = (sum*31 + int(r)) % 1000000
	}
	return PairCode(fmt.Sprintf("%06d", sum))
}

func registerDevice(t *testing.T, reg Registry, id DeviceID) registeredDevice {
	t.Helper()
	code := testPairCode(id)
	reply, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID:     id,
		PubKey:       []byte{0x01, 0x02},
		Candidates:   []Candidate{{Addr: "192.168.1.10", Port: 24801, Proto: "udp", Kind: "host", Priority: 10}},
		Capabilities: []string{"h264", "clipboard"},
		Profile:      "office",
		PairCode:     code,
	})
	if err != nil {
		t.Fatalf("Register(%s) 失败：%v", id, err)
	}
	return registeredDevice{DeviceID: reply.DeviceID, PairCode: code}
}

// mustHeartbeat / mustSweepNothing 收的是「设备被判活 → 清理循环不命中任何设备」这段前提：
// 五个用例各抄过一遍同样的四行，彼此只差 t.Fatalf 的措辞。措辞留作参数，断言只剩一处维护。
func mustHeartbeat(t *testing.T, reg Registry, id DeviceID) {
	t.Helper()
	if err := reg.Heartbeat(context.Background(), id); err != nil {
		t.Fatalf("心跳失败：%v", err)
	}
}

func mustSweepNothing(t *testing.T, reg Registry, why string) {
	t.Helper()
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("%s，实际清理 %d 个设备", why, removed)
	}
}

func assertPairCodeInvalid(t *testing.T, reg Registry, code PairCode, why string) {
	t.Helper()
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: code, RemoteAddr: "203.0.113.102:9000"}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("%s：应返回 PAIR_CODE_INVALID，实际 %v", why, err)
	}
}

// ---------------------------------------------------------------------------
// 注册
// ---------------------------------------------------------------------------

func TestRegisterAcceptsPresetPairCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-a")

	if !ValidPairCode(reply.PairCode) {
		t.Fatalf("配对码不是 6 位数字：%q", reply.PairCode)
	}
	if reply.DeviceID != "dev-a" {
		t.Fatalf("DeviceID 不一致：%q", reply.DeviceID)
	}
	// 注册后码必须真能用（不是"回执好看"）。
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.200:9000"}); err != nil {
		t.Fatalf("自设码注册后应可查询：%v", err)
	}
}

func TestRegisterEmptyDeviceIDIsRejected(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	_, err := reg.Register(context.Background(), RegisterRequest{})
	if err == nil {
		t.Fatal("空 device_id 必须被拒绝")
	}
	if !errors.Is(err, protocol.ErrorAuthFailed) {
		t.Fatalf("错误码应为 AUTH_FAILED，实际 %v", err)
	}
}

func TestRegisterAgainKeepsSessionAndReplacesOldCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	first := registerDevice(t, reg, "dev-a")

	if err := reg.Connect(context.Background(), "sess-1", "dev-a", "10.0.0.1"); err != nil {
		t.Fatalf("Connect 失败：%v", err)
	}

	// 同一台设备用同一个码重连：必须成功（这是最常见的一条路），码不变。
	same := registerDevice(t, reg, "dev-a")
	if same.PairCode != first.PairCode {
		t.Fatalf("重连不该换码：%q -> %q", first.PairCode, same.PairCode)
	}

	// 用户改码：旧码立即失效，新码生效。
	const changed = PairCode("135790")
	if _, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID: "dev-a", PubKey: []byte{0x01, 0x02}, PairCode: changed,
	}); err != nil {
		t.Fatalf("改码注册失败：%v", err)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: first.PairCode, RemoteAddr: "203.0.113.103:9000"}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("旧码应失效（PAIR_CODE_INVALID），实际 %v", err)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: changed, RemoteAddr: "203.0.113.103:9001"}); err != nil {
		t.Fatalf("新码应可用：%v", err)
	}

	// 会话不能被「重新注册」解绑
	if err := reg.ExchangeCandidate(context.Background(), "sess-1", Candidate{Addr: "1.2.3.4", Port: 9, Proto: "udp"}); err != nil {
		t.Fatalf("重复注册不该解绑会话：%v", err)
	}
}

func TestLookupIsReusable(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-a")

	lookup, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: "10.0.0.9"})
	if err != nil {
		t.Fatalf("首次 Lookup 失败：%v", err)
	}
	if lookup.Device.ID != "dev-a" {
		t.Fatalf("查询到的设备不对：%q", lookup.Device.ID)
	}
	if len(lookup.Candidates) != 1 {
		t.Fatalf("应带回注册时的候选，实际 %d 个", len(lookup.Candidates))
	}

	// 自设码长期有效：第二次（以及第 n 次）必须照样能查。
	// 一次性语义在 rev 19 已随随机码一起删除 —— 它和「自己定一个一直用」直接冲突。
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: "10.0.0.9"}); err != nil {
		t.Fatalf("自设码应可重复查询：%v", err)
	}
}

func TestLookupRejectsUnknownAndEmptyCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: "000000", RemoteAddr: "203.0.113.104:9000"}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("未知码应返回 PAIR_CODE_INVALID，实际 %v", err)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{RemoteAddr: "203.0.113.105:9000"}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("空码应返回 PAIR_CODE_INVALID，实际 %v", err)
	}
}

func TestLookupRateLimitedAfterRepeatedFailures(t *testing.T) {
	reg, clock := newTestRegistry(t, func(options *Options) {
		options.MaxFailPerIP = 2
		options.FailWindow = time.Minute
	})
	const requester = "203.0.113.7"

	for attempt := 0; attempt < 2; attempt++ {
		if _, err := reg.Lookup(context.Background(), LookupRequest{Code: "111111", RemoteAddr: requester}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次应为 PAIR_CODE_INVALID，实际 %v", attempt+1, err)
		}
	}

	_, err := reg.Lookup(context.Background(), LookupRequest{Code: "111111", RemoteAddr: requester})
	if !errors.Is(err, protocol.ErrorRateLimited) {
		t.Fatalf("超过失败上限应返回 RATE_LIMITED，实际 %v", err)
	}
	var rateErr *Error
	if !errors.As(err, &rateErr) {
		t.Fatalf("应能取出 *Error，实际 %T", err)
	}
	if rateErr.RetryAfter <= 0 || rateErr.RetryAfter > time.Minute {
		t.Fatalf("RetryAfter 不合理：%v", rateErr.RetryAfter)
	}

	// 窗口过后重新允许
	clock.Advance(61 * time.Second)
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: "111111", RemoteAddr: requester}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("窗口过后应恢复为 PAIR_CODE_INVALID，实际 %v", err)
	}
}

func TestLookupSuccessResetsFailureCounter(t *testing.T) {
	reg, _ := newTestRegistry(t, func(options *Options) {
		options.MaxFailPerIP = 2
	})
	const requester = "203.0.113.8"
	reply := registerDevice(t, reg, "dev-a")

	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: "999999", RemoteAddr: requester}); err == nil {
		t.Fatal("错误码应失败")
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: requester}); err != nil {
		t.Fatalf("成功查询应被允许（并把失败计数清零）：%v", err)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: "999999", RemoteAddr: requester}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("成功后计数应清零，不该立刻限流：%v", err)
	}
}

// ---------------------------------------------------------------------------
// 会话 / 候选 / 中继
// ---------------------------------------------------------------------------

func TestConnectRequiresRegisteredDevice(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	if err := reg.Connect(context.Background(), "sess-x", "ghost", ""); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("未注册设备应返回 DEVICE_OFFLINE，实际 %v", err)
	}
	if err := reg.Connect(context.Background(), "", "dev-a", ""); err == nil {
		t.Fatal("空 session_id 必须被拒绝")
	}
}

func TestConnectRejectsSecondDeviceOnSameSession(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	registerDevice(t, reg, "dev-b")

	if err := reg.Connect(context.Background(), "sess-1", "dev-a", "10.0.0.1"); err != nil {
		t.Fatalf("首次 Connect 失败：%v", err)
	}
	if err := reg.Connect(context.Background(), "sess-1", "dev-b", "10.0.0.2"); !errors.Is(err, protocol.ErrorBusy) {
		t.Fatalf("同一会话换设备应返回 BUSY，实际 %v", err)
	}
}

func TestExchangeCandidateDeduplicates(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	if err := reg.Connect(context.Background(), "sess-1", "dev-a", ""); err != nil {
		t.Fatalf("Connect 失败：%v", err)
	}

	ctx := context.Background()
	first := Candidate{Addr: "10.0.0.1", Port: 5000, Proto: "udp", Kind: "host", Priority: 100}
	second := Candidate{Addr: "10.0.0.2", Port: 5001, Proto: "tcp", Kind: "srflx", Priority: 50}
	for _, candidate := range []Candidate{first, first, second} {
		if err := reg.ExchangeCandidate(ctx, "sess-1", candidate); err != nil {
			t.Fatalf("ExchangeCandidate 失败：%v", err)
		}
	}

	if err := reg.ExchangeCandidate(ctx, "sess-1", Candidate{Addr: "10.0.0.3"}); !errors.Is(err, protocol.ErrorNetworkUnreachable) {
		t.Fatalf("缺端口的候选应被拒绝，实际 %v", err)
	}
	if err := reg.ExchangeCandidate(ctx, "sess-x", second); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("不存在的会话应返回 DEVICE_OFFLINE，实际 %v", err)
	}
}

func TestRelayGrantIsIssuedPerSession(t *testing.T) {
	reg, clock := newTestRegistry(t, withRelay)
	registerDevice(t, reg, "dev-a")
	if err := reg.Connect(context.Background(), "sess-1", "dev-a", ""); err != nil {
		t.Fatalf("Connect 失败：%v", err)
	}

	grant, err := reg.Relay(context.Background(), "sess-1")
	if err != nil {
		t.Fatalf("Relay 失败：%v", err)
	}
	// 地址/端口来自配置，不再是占位串 + 0。
	if grant.Addr != "relay.nycdesk.test" || grant.Port != 3002 {
		t.Fatalf("中继地址应取自配置，实际 %s:%d", grant.Addr, grant.Port)
	}
	if grant.ExpiresAt.IsZero() || !grant.ExpiresAt.Equal(clock.Now().Add(60*time.Second)) {
		t.Fatalf("过期时间应为 签发时刻+TTL，实际 %v", grant.ExpiresAt)
	}
	// 令牌必须能被**中继侧那份校验器**验过：签发与校验共用 relaytoken，
	// 这一步等于把 W2.3 与 W2.4 的接口焊在一起（地址对了但票验不过是最常见的半成品）。
	verifier := relaytoken.NewVerifier(testRelaySecret, clock.Now)
	if _, err := verifier.Verify(grant.Token); err != nil {
		t.Fatalf("签发的令牌应能验签：%v", err)
	}

	// 未启用中继的服务器：明确拒，而不是发占位票。
	plain, _ := newTestRegistry(t, nil)
	registerDevice(t, plain, "dev-b")
	if err := plain.Connect(context.Background(), "sess-p", "dev-b", ""); err != nil {
		t.Fatalf("Connect: %v", err)
	}
	if _, err := plain.Relay(context.Background(), "sess-p"); !errors.Is(err, protocol.ErrorRelayRequired) {
		t.Fatalf("未配置中继应返回 RELAY_REQUIRED，实际 %v", err)
	}

	if _, err := reg.Relay(context.Background(), "sess-missing"); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("不存在的会话应返回 DEVICE_OFFLINE，实际 %v", err)
	}
}

// 重新授权：同一会话可以反复申请中继票，每次都是全新的一张（新 nonce、新代数），
// 旧票代数落后。这条是"断链后能重新拿到票"的地基——如果只允许申请一次，
// 一次 30 秒的信号空档就会把会话永久终结。
func TestRelayReissueYieldsNewerGeneration(t *testing.T) {
	reg, clock := newTestRegistry(t, withRelay)
	ctx := context.Background()
	registerDevice(t, reg, "dev-host")
	if err := reg.Connect(ctx, "sess-reauth", "dev-host", ""); err != nil {
		t.Fatalf("Connect: %v", err)
	}

	first, err := reg.Relay(ctx, "sess-reauth")
	if err != nil {
		t.Fatalf("首次申请: %v", err)
	}
	second, err := reg.Relay(ctx, "sess-reauth")
	if err != nil {
		t.Fatalf("重新申请: %v", err)
	}
	if first.Generation != 1 || second.Generation != 2 {
		t.Fatalf("代数应逐次递增：first=%d second=%d", first.Generation, second.Generation)
	}
	if first.Token == second.Token {
		t.Fatal("重新申请必须签出不同的票（否则重放面没变）")
	}

	// 两张票都仍是**结构上有效**的票据，只是代数不同：判新旧是验证方（中继）的事。
	verifier := relaytoken.NewVerifier(testRelaySecret, clock.Now)
	oldClaims, err := verifier.Verify(first.Token)
	if err != nil {
		t.Fatalf("旧票应仍可验签（是否作废由中继按代数判）：%v", err)
	}
	newClaims, err := verifier.Verify(second.Token)
	if err != nil {
		t.Fatalf("新票应可验签：%v", err)
	}
	if oldClaims.Generation >= newClaims.Generation {
		t.Fatalf("旧票代数必须小于新票：%d vs %d", oldClaims.Generation, newClaims.Generation)
	}
	// 有效期也必须刷新：否则"重新申请"只是换了个 nonce，票仍会在几秒后过期。
	if !second.ExpiresAt.After(first.ExpiresAt) && !second.ExpiresAt.Equal(first.ExpiresAt) {
		t.Fatalf("新票的过期时间不应早于旧票：%v vs %v", second.ExpiresAt, first.ExpiresAt)
	}
}

// ---------------------------------------------------------------------------
// 心跳 / 清理 / 限额 / 并发 / 关闭
// ---------------------------------------------------------------------------

// heartbeatWindow 是这个 registry 实际生效的心跳窗口。
//
// 用例一律从它取时间，不再写 9s / 10s 这类魔数：窗口是策略（2026-12-02 从 9s 放宽到
// 30s），写成魔数会让"改策略"看起来像"改语义"，而且下一次调整还得再改一遍。
func heartbeatWindow(t *testing.T, reg Registry) time.Duration {
	t.Helper()
	concrete, ok := reg.(*registry)
	if !ok {
		t.Fatalf("测试用的 registry 不是 *registry：%T", reg)
	}
	if concrete.opts.HeartbeatTimeout <= 0 {
		t.Fatalf("心跳窗口必须为正，实际 %v", concrete.opts.HeartbeatTimeout)
	}
	return concrete.opts.HeartbeatTimeout
}

func TestHeartbeatRefreshesLastSeen(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")

	clock.Advance(heartbeatWindow(t, reg) - time.Second)
	mustHeartbeat(t, reg, "dev-a")
	mustSweepNothing(t, reg, "心跳后不该被清理")
	if err := reg.Heartbeat(context.Background(), "ghost"); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("未知设备心跳应返回 DEVICE_OFFLINE，实际 %v", err)
	}
}

func TestSweepRemovesTimedOutDeviceAndItsSession(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-a")
	if err := reg.Connect(context.Background(), "sess-1", "dev-a", ""); err != nil {
		t.Fatalf("Connect 失败：%v", err)
	}

	window := heartbeatWindow(t, reg)
	clock.Advance(window - time.Second)
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("未超时不该清理，实际 %d", removed)
	}

	clock.Advance(2 * time.Second) // 累计超过窗口 1s
	if removed := reg.Sweep(context.Background()); removed != 1 {
		t.Fatalf("超时后应清理 1 个设备，实际 %d", removed)
	}

	if err := reg.Connect(context.Background(), "sess-2", "dev-a", ""); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("被清理后应返回 DEVICE_OFFLINE，实际 %v", err)
	}
	assertPairCodeInvalid(t, reg, reply.PairCode, "设备被清理后")
}

func TestDeviceLimitIsEnforced(t *testing.T) {
	reg, _ := newTestRegistry(t, func(options *Options) {
		options.MaxDevices = 2
	})
	registerDevice(t, reg, "dev-a")
	registerDevice(t, reg, "dev-b")
	if _, err := reg.Register(context.Background(), RegisterRequest{DeviceID: "dev-c", PairCode: "777777"}); err == nil {
		t.Fatal("超过设备上限必须被拒绝")
	}
	// 已存在设备重新注册不受上限影响
	if _, err := reg.Register(context.Background(), RegisterRequest{
		DeviceID: "dev-a", PairCode: testPairCode("dev-a"),
	}); err != nil {
		t.Fatalf("已存在设备重新注册不该被上限拦住：%v", err)
	}
}

func TestConcurrentRegistrationsAreRaceFree(t *testing.T) {
	// 本用例验的是并发注册的竞态与码唯一性，不是注册限流：把限流阈值抬高以隔离变量。
	reg, _ := newTestRegistry(t, func(options *Options) {
		options.MaxRegisterPerIP = 1000
		options.MaxRegisterGlobal = 1000
	})
	const workers = 100

	var wg sync.WaitGroup
	wg.Add(workers)
	errs := make(chan error, workers)
	codes := make(chan PairCode, workers)
	for index := 0; index < workers; index++ {
		go func(id int) {
			defer wg.Done()
			deviceID := DeviceID(fmt.Sprintf("dev-%03d", id))
			code := testPairCode(deviceID)
			if _, err := reg.Register(context.Background(), RegisterRequest{
				DeviceID: deviceID,
				PairCode: code,
			}); err != nil {
				errs <- err
				return
			}
			codes <- code
		}(index)
	}
	wg.Wait()
	close(errs)
	close(codes)

	for err := range errs {
		t.Fatalf("并发注册失败：%v", err)
	}
	seen := make(map[PairCode]bool)
	for code := range codes {
		if seen[code] {
			t.Fatalf("配对码重复发放：%q", code)
		}
		seen[code] = true
	}
	if len(seen) != workers {
		t.Fatalf("期望 %d 个不同配对码，实际 %d", workers, len(seen))
	}
}

func TestClosedRegistryRejectsOperations(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	if err := reg.Close(); err != nil {
		t.Fatalf("Close 失败：%v", err)
	}

	ctx := context.Background()
	if _, err := reg.Register(ctx, RegisterRequest{DeviceID: "dev-b"}); err == nil {
		t.Fatal("关闭后 Register 必须失败")
	}
	if _, err := reg.Lookup(ctx, LookupRequest{Code: "123456", RemoteAddr: "203.0.113.108:9000"}); err == nil {
		t.Fatal("关闭后 Lookup 必须失败")
	}
	if err := reg.Connect(ctx, "s", "dev-a", ""); err == nil {
		t.Fatal("关闭后 Connect 必须失败")
	}
	if err := reg.Heartbeat(ctx, "dev-a"); err == nil {
		t.Fatal("关闭后 Heartbeat 必须失败")
	}
	if removed := reg.Sweep(ctx); removed != 0 {
		t.Fatalf("关闭后 Sweep 应返回 0，实际 %d", removed)
	}
}

func TestContextCancellationIsReported(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, err := reg.Register(ctx, RegisterRequest{DeviceID: "dev-a"}); !errors.Is(err, protocol.ErrorTimeout) {
		t.Fatalf("已取消的 ctx 应返回 TIMEOUT，实际 %v", err)
	}
}

func TestErrorsIsMatchesErrorCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	_, err := reg.Lookup(context.Background(), LookupRequest{Code: "123456", RemoteAddr: "203.0.113.109:9000"})

	if !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("errors.Is(err, protocol.ErrorPairCodeInvalid) 应为真，实际 err=%v", err)
	}
	if errors.Is(err, protocol.ErrorBusy) {
		t.Fatal("不该匹配到别的错误码")
	}
	if !errors.Is(err, &Error{Code: protocol.ErrorPairCodeInvalid}) {
		t.Fatal("errors.Is 应支持 *Error 目标")
	}
	// 指针为 nil 时 Is 不应 panic
	var nilErr *Error
	if nilErr.Is(nil) {
		t.Fatal("nil *Error 的 Is 应返回 false")
	}
	if nilErr.Error() != "<nil>" {
		t.Fatalf("nil *Error 的 Error() 应安全，实际 %q", nilErr.Error())
	}
}

func TestNewAppliesProtocolHeartbeatDefault(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")

	// 默认超时必须等于协议里的 signaling_heartbeat_timeout_ms（30000）
	expected := time.Duration(protocol.SignalingHeartbeatTimeoutMs) * time.Millisecond
	if got := heartbeatWindow(t, reg); got != expected {
		t.Fatalf("默认心跳窗口应为 %v，实际 %v", expected, got)
	}
	clock.Advance(expected)
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("恰好等于超时阈值时不应清理，实际 %d", removed)
	}
	clock.Advance(time.Millisecond)
	if removed := reg.Sweep(context.Background()); removed != 1 {
		t.Fatalf("超过阈值 1ms 应清理，实际 %d", removed)
	}
}

// newViewerSession 起一条"被控端已注册 + 主控端已 connect"的会话，并把两端的转推
// 落到调用方给的切片里。w16、relay 与 punch 三族用例的 setup 逐行相同 —— 各抄一遍
// 就是门禁要抓的那类重复（dup 是比例制，多写一份不会变安全）。
func newViewerSession(t *testing.T, sessionID SessionID, hostSink, viewerSink *[]any) (Registry, Peer, Peer) {
	t.Helper()
	reg, hostPeer, viewerPeer, _ := newViewerSessionWith(t, nil, sessionID, hostSink, viewerSink)
	return reg, hostPeer, viewerPeer
}

// newViewerSessionWith 同上，额外允许改 Options（中继那类用例要 withRelay），并交出 clock。
func newViewerSessionWith(t *testing.T, mutate func(*Options), sessionID SessionID, hostSink,
	viewerSink *[]any) (Registry, Peer, Peer, *fakeClock) {
	t.Helper()
	reg, clock := newTestRegistry(t, mutate)
	registerDevice(t, reg, "dev-host")
	if hostSink == nil {
		hostSink = new([]any)
	}
	if viewerSink == nil {
		viewerSink = new([]any)
	}
	hostPeer := collectPeer("p-host", "dev-host", hostSink)
	viewerPeer := collectPeer("p-view", "", viewerSink)
	newViewerSessionPeers(t, reg, sessionID, hostPeer, viewerPeer)
	return reg, hostPeer, viewerPeer, clock
}

// newViewerSessionPeers 只做「host 连接挂上 + viewer 发起 connect」这两步。
//
// 为什么单独抽出来：newViewerSessionWith 与 peer_state 的用例各自造自己的 Peer（一个只收
// 内容流、一个连 peer_state 一起收），但这两步必须只有一份实现 —— 各抄一遍正是 dup 门禁
// 要抓的那类重复（比例制，多写一份不会变安全）。attach/connect 的失败措辞也只有一处维护。
func newViewerSessionPeers(t *testing.T, reg Registry, sessionID SessionID, hostPeer, viewerPeer Peer) {
	t.Helper()
	ctx := context.Background()
	if err := reg.AttachPeer(ctx, hostPeer); err != nil {
		t.Fatalf("AttachPeer(host): %v", err)
	}
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: sessionID, Target: "dev-host", Requester: viewerPeer,
	}); err != nil {
		t.Fatalf("ConnectWithPeer: %v", err)
	}
}
