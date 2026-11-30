package registry

import (
	"context"
	"errors"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
)

// 自设配对码（schema_rev 17）的行为契约。
//
// 这一组用例守的是「用户自己定一个码一直用」这件事的四个面：
//  1. 自设码长期有效：不随 TTL 过期、不被一次 lookup 消费；
//  2. 冲突必须明确拒绝（PAIR_CODE_TAKEN），且**不许**静默落回随机码；
//  3. 同一台设备重复注册自己的码是成功（重连/心跳恢复走这条路）；
//  4. 不传码时一切照旧（随机码 + 一次性），老客户端/老宿主不受影响。

const presetTestCode = PairCode("123456")

func registerWithCode(t *testing.T, reg Registry, id DeviceID, code PairCode) (RegisterReply, error) {
	t.Helper()
	return reg.Register(context.Background(), RegisterRequest{
		DeviceID: id,
		PubKey:   []byte{0x01, 0x02},
		PairCode: code,
	})
}

func lookupCode(t *testing.T, reg Registry, code PairCode, remote string) (LookupReply, error) {
	t.Helper()
	return reg.Lookup(context.Background(), LookupRequest{Code: code, RemoteAddr: remote})
}

// 自设码必须是长期有效的：跨过默认 TTL 之后仍然能查，而且查完还能再查。
//
// 为什么不只看第一次：一次性码第一次也成功。这条用例真正的断言在「第二次」和
// 「TTL 之后」——只断言第一次会让一条"仍然一次性"的实现整条绿。
func TestPresetPairCodeSurvivesTTLAndRepeatedLookup(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)

	reply, err := registerWithCode(t, reg, "dev-preset", presetTestCode)
	if err != nil {
		t.Fatalf("带自设码注册失败：%v", err)
	}
	if reply.PairCode != presetTestCode {
		t.Fatalf("生效的码不是请求的码：%q", reply.PairCode)
	}
	if !reply.ExpiresAt.IsZero() {
		t.Fatalf("自设码不应有过期时间（expires_at_ms 必须是 0），实际 %v", reply.ExpiresAt)
	}

	first, err := lookupCode(t, reg, presetTestCode, "203.0.113.201:9101")
	if err != nil {
		t.Fatalf("第一次查询失败：%v", err)
	}
	if first.Device.ID != "dev-preset" {
		t.Fatalf("查询到错误的设备：%q", first.Device.ID)
	}

	second, err := lookupCode(t, reg, presetTestCode, "203.0.113.201:9102")
	if err != nil {
		t.Fatalf("第二次查询失败（一次性码会被消费，自设码不该）：%v", err)
	}
	if second.Device.ID != "dev-preset" {
		t.Fatalf("第二次查询到错误的设备：%q", second.Device.ID)
	}

	// 越过默认 TTL（10 分钟）很远：长期有效不依赖运维把 TTL 调长。
	clock.Advance(DefaultPairCodeTTL + 24*time.Hour)
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.201:9103"); err != nil {
		t.Fatalf("跨过 TTL 后自设码失效了：%v", err)
	}

	// Sweep 也不能把它扫掉：心跳新鲜的设备 + 不过期的码，清理循环两头都不该命中。
	// （心跳由宿主每 3s 一次跑着，所以"设备仍在线"要显式制造，不能靠寄存器里的旧时间戳。）
	if err := reg.Heartbeat(context.Background(), "dev-preset"); err != nil {
		t.Fatalf("心跳失败：%v", err)
	}
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("设备仍在线，Sweep 不应清理任何设备：removed=%d", removed)
	}
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.201:9104"); err != nil {
		t.Fatalf("Sweep 之后自设码失效了：%v", err)
	}
}

// 两台不同的在线被控端请求同一个码：后来的必须被明确拒绝，且原设备不受影响。
func TestPresetPairCodeConflictIsRejected(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-first", presetTestCode); err != nil {
		t.Fatalf("第一台注册失败：%v", err)
	}
	_, err := registerWithCode(t, reg, "dev-second", presetTestCode)
	if err == nil {
		t.Fatal("第二台设备用了同一个自设码，应当被拒绝，实际注册成功（静默改随机码同样不允许）")
	}
	if !errors.Is(err, protocol.ErrorPairCodeTaken) {
		t.Fatalf("拒绝原因必须是 PAIR_CODE_TAKEN，实际 %v", err)
	}

	// 被拒的那台不能留下任何半成品：它既没有占到这个码，也不该出现在设备表里。
	if _, lookupErr := lookupCode(t, reg, presetTestCode, "203.0.113.202:9201"); lookupErr != nil {
		t.Fatalf("冲突拒绝后原设备的码失效了：%v", lookupErr)
	}
	if _, exists := reg.(*registry).devices["dev-second"]; exists {
		t.Fatal("冲突的注册不应当在设备表里留下记录")
	}
}

// 同一台设备重复注册自己的码（重连、心跳恢复、改监听参数）必须成功 —— 不是冲突。
//
// 这一条是「自设码能让用户一直用」的实际前提：宿主每次启动都会注册一次，
// 若把自己判成冲突，用户看到的就是「开机后第一次能用，之后再也连不上」。
func TestPresetPairCodeSameDeviceReregisterSucceeds(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-same", presetTestCode); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	reply, err := registerWithCode(t, reg, "dev-same", presetTestCode)
	if err != nil {
		t.Fatalf("同一台设备重复注册自己的码必须是成功：%v", err)
	}
	if reply.PairCode != presetTestCode {
		t.Fatalf("重复注册后码变了：%q", reply.PairCode)
	}
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.203:9301"); err != nil {
		t.Fatalf("重复注册后查询失败：%v", err)
	}
}

// 换码 = 旧码立即作废。「有效期到下次修改为止」的后半句就落在这条上。
func TestPresetPairCodeChangeInvalidatesOldCode(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-change", presetTestCode); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	const nextCode = PairCode("654321")
	if _, err := registerWithCode(t, reg, "dev-change", nextCode); err != nil {
		t.Fatalf("换码注册失败：%v", err)
	}
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.204:9401"); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("旧码必须立即失效（PAIR_CODE_INVALID），实际 %v", err)
	}
	if _, err := lookupCode(t, reg, nextCode, "203.0.113.204:9402"); err != nil {
		t.Fatalf("新码必须可用：%v", err)
	}
}

// 用户改回"不设码"（比如删掉设置文件）：退回随机码，且旧的自设码作废。
func TestPresetPairCodeClearedFallsBackToRandom(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-back", presetTestCode); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	reply, err := registerWithCode(t, reg, "dev-back", "")
	if err != nil {
		t.Fatalf("不带码重新注册失败：%v", err)
	}
	if reply.PairCode == presetTestCode {
		t.Fatal("不传码时应重新随机生成，实际沿用了旧的自设码")
	}
	if !ValidPairCode(reply.PairCode) {
		t.Fatalf("回退后的码不是 6 位数字：%q", reply.PairCode)
	}
	if !reply.ExpiresAt.After(time.Date(2026, time.January, 1, 0, 0, 0, 0, time.UTC)) {
		t.Fatalf("随机码必须带 TTL，实际 expires=%v", reply.ExpiresAt)
	}
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.205:9501"); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("旧的自设码必须失效，实际 %v", err)
	}
}

// 格式不合法的自设码在服务端也要拒（宿主的本地校验不算数：协议是公开的）。
func TestPresetPairCodeFormatIsValidated(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	for _, bad := range []PairCode{"12345", "1234567", "12a456", " 12345", ""} {
		if bad == "" {
			continue // 空 = 不设码，是合法输入（走随机码分支）
		}
		_, err := registerWithCode(t, reg, "dev-bad", bad)
		if !errors.Is(err, protocol.ErrorPairCodeInvalid) {
			t.Fatalf("码 %q 应被 PAIR_CODE_INVALID 拒绝，实际 %v", bad, err)
		}
	}
}

// 不传 --pair-code 时的老行为必须逐条保持：6 位随机、有 TTL、查一次即焚。
//
// 这条是防止「加了新分支顺手改了默认路径」的回归钉子：老客户端/老宿主不知道
// schema_rev 17 的存在，它们看到的必须与 rev 16 一模一样。
func TestRandomPairCodeStaysOneShotWithoutPreset(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)

	reply := registerDevice(t, reg, "dev-random")
	if !ValidPairCode(reply.PairCode) {
		t.Fatalf("随机码不是 6 位数字：%q", reply.PairCode)
	}
	if reply.ExpiresAt.IsZero() {
		t.Fatal("随机码必须带 TTL（自设码才是 0）")
	}
	if _, err := lookupCode(t, reg, reply.PairCode, "203.0.113.206:9601"); err != nil {
		t.Fatalf("第一次查询应成功：%v", err)
	}
	if _, err := lookupCode(t, reg, reply.PairCode, "203.0.113.206:9602"); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
		t.Fatalf("随机码必须一次性（第二次 PAIR_CODE_INVALID），实际 %v", err)
	}

	// TTL 仍然生效：未消费的新码过了 TTL 就是 PAIR_CODE_EXPIRED。
	second := registerDevice(t, reg, "dev-random-2")
	clock.Advance(DefaultPairCodeTTL + time.Second)
	if _, err := lookupCode(t, reg, second.PairCode, "203.0.113.206:9603"); !errors.Is(err, protocol.ErrorPairCodeExpired) {
		t.Fatalf("随机码过了 TTL 应 PAIR_CODE_EXPIRED，实际 %v", err)
	}
}

// 被控端离线（Sweep 清掉）之后，它的自设码可以给另一台接管 —— 冲突判定只针对
// **在线**被控端。这条不是"顺手放行"，而是冲突语义的定义：离线设备没有会话可抢，
// 却永久占住一个用户想用的码，会让"换一台机器继续用这个码"变得不可能。
func TestPresetPairCodeReleasedWhenDeviceGoesOffline(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-old", presetTestCode); err != nil {
		t.Fatalf("注册失败：%v", err)
	}
	clock.Advance(reg.(*registry).opts.HeartbeatTimeout + time.Second)
	if removed := reg.Sweep(context.Background()); removed != 1 {
		t.Fatalf("心跳超时后应清理 1 台设备，实际 %d", removed)
	}
	if _, err := registerWithCode(t, reg, "dev-new", presetTestCode); err != nil {
		t.Fatalf("离线设备的码应可被接管，实际：%v", err)
	}
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.207:9701"); err != nil {
		t.Fatalf("接管后查询失败：%v", err)
	}
}
