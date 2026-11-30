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
//  4. 不传码的注册被**明确拒绝**（rev 19：服务端已彻底删除随机生成）。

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
	// 回执里不再有码（rev 19 删了字段）：这里能验的是"请求的码确实生效了"，
	// 也就是下面紧接着的那次 lookup。reply.PairCode 已经不存在，写它才是回归。
	if reply.DeviceID != "dev-preset" {
		t.Fatalf("回执的 device_id 不对：%q", reply.DeviceID)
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

	// 越过一整天：长期有效不依赖任何 TTL 配置（rev 19 已经没有 TTL 这回事）。
	clock.Advance(24 * time.Hour)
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
	if _, err := registerWithCode(t, reg, "dev-same", presetTestCode); err != nil {
		t.Fatalf("同一台设备重复注册自己的码必须是成功：%v", err)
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

// 不带码注册（比如用户删了设置文件）现在只会被拒：服务端不再替它生成码。
func TestPresetPairCodeMissingIsRejected(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	if _, err := registerWithCode(t, reg, "dev-back", presetTestCode); err != nil {
		t.Fatalf("首次注册失败：%v", err)
	}
	_, err := registerWithCode(t, reg, "dev-back", "")
	if !errors.Is(err, protocol.ErrorPairCodeRequired) {
		t.Fatalf("不带码注册应被 PAIR_CODE_REQUIRED 拒绝，实际 %v", err)
	}
	// 旧的自设码不受影响：被拒的注册不该动既有状态。
	if _, err := lookupCode(t, reg, presetTestCode, "203.0.113.205:9501"); err != nil {
		t.Fatalf("被拒的注册不该让既有码失效：%v", err)
	}
}

func TestPresetPairCodeFormatIsValidated(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)

	for _, bad := range []PairCode{"12345", "1234567", "12a456", " 12345"} {
		_, err := registerWithCode(t, reg, "dev-bad", bad)
		if !errors.Is(err, protocol.ErrorPairCodeInvalid) {
			t.Fatalf("码 %q 应被 PAIR_CODE_INVALID 拒绝，实际 %v", bad, err)
		}
	}
}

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
