package registry

// 批次 4（NYCD-367）的边界回归：S-02 注册顺序与限流、S-03 会话/候选上界与回收。
//
// 这些用例与 hardening_test.go 的分工：那边测配对码猜测节流，这里测「匿名注册/连接
// 能把持久库或内存表撑到多大」。

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"nycdesk/signaling/internal/identity"
	"nycdesk/signaling/internal/protocol"
)

// S-02：被拒的注册（码被占 / 设备表满）不能留下持久身份绑定。
func TestRejectedRegisterDoesNotBindIdentity(t *testing.T) {
	ctx := context.Background()

	// 码被另一台在线设备占用。
	f := newTOFUFixture(t, 0)
	f.mustRegister(t, "dev-a", tofuKeyA)
	_, err := f.reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-b", PubKey: tofuKeyB, PairCode: testPairCode("dev-a"),
	})
	if !errors.Is(err, protocol.ErrorPairCodeTaken) {
		t.Fatalf("撞码注册应返回 PAIR_CODE_TAKEN，实际 %v", err)
	}
	if f.store.Len() != 1 {
		t.Fatalf("被拒注册写入了身份存储：%d 条", f.store.Len())
	}
	// 用另一把公钥注册 dev-b 必须成功（首次信任）：若刚才已把 B 绑上，这里会 IDENTITY_CHANGED。
	keyC := bytes.Repeat([]byte{0x4C}, 91)
	if _, err := f.register(t, "dev-b", keyC); err != nil {
		t.Fatalf("被拒注册留下了 dev-b 的绑定（换钥注册被拒）：%v", err)
	}

	// 设备表已满。
	path := filepath.Join(t.TempDir(), "device_identities.json")
	store, err := identity.Open(path, 0)
	if err != nil {
		t.Fatalf("打开身份存储失败：%v", err)
	}
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.Identity = store
		o.MaxDevices = 1
	})
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-full-a", PubKey: tofuKeyA, PairCode: "111111",
	}); err != nil {
		t.Fatalf("首个注册失败：%v", err)
	}
	if _, err := reg.Register(ctx, RegisterRequest{
		DeviceID: "dev-full-b", PubKey: tofuKeyB, PairCode: "222222",
	}); err == nil {
		t.Fatal("设备表满时新设备注册必须被拒")
	}
	if store.Len() != 1 {
		t.Fatalf("设备表满被拒后身份存储被写入：%d 条", store.Len())
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("读身份存储失败：%v", err)
	}
	if strings.Contains(string(raw), "dev-full-b") {
		t.Fatalf("设备表满被拒的注册仍落盘了：%s", raw)
	}
}

// S-02：单来源与全站注册限流都必须生效，且窗口过后恢复。
func TestRegisterRateLimitPerSourceAndGlobal(t *testing.T) {
	ctx := context.Background()
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.MaxRegisterPerIP = 2
		o.MaxRegisterGlobal = 3
		o.RegisterWindow = time.Minute
	})
	registerFrom := func(id DeviceID, remote string) error {
		_, err := reg.Register(ctx, RegisterRequest{
			DeviceID: id, PairCode: testPairCode(id), RemoteAddr: remote,
		})
		return err
	}
	if err := registerFrom("dev-1", "203.0.113.1:1000"); err != nil {
		t.Fatalf("第 1 次注册失败：%v", err)
	}
	// 同源不同端口算同一个桶。
	if err := registerFrom("dev-2", "203.0.113.1:2000"); err != nil {
		t.Fatalf("第 2 次注册失败：%v", err)
	}
	err := registerFrom("dev-3", "203.0.113.1:3000")
	if !errors.Is(err, protocol.ErrorRateLimited) {
		t.Fatalf("单来源超过上限应 RATE_LIMITED，实际 %v", err)
	}
	var rateErr *Error
	if !errors.As(err, &rateErr) || rateErr.RetryAfter <= 0 {
		t.Fatalf("RATE_LIMITED 必须带非零 retry_after，实际 %v", err)
	}
	// 另一个来源仍可用（全局还剩 1 次）。
	if err := registerFrom("dev-4", "203.0.113.2:1000"); err != nil {
		t.Fatalf("另一来源应仍可注册：%v", err)
	}
	// 全局额度用完：第三个来源也被拒。
	if err := registerFrom("dev-5", "203.0.113.3:1000"); !errors.Is(err, protocol.ErrorRateLimited) {
		t.Fatalf("全站超过上限应 RATE_LIMITED，实际 %v", err)
	}
	// 窗口过后恢复。
	clock.Advance(61 * time.Second)
	if err := registerFrom("dev-6", "203.0.113.1:4000"); err != nil {
		t.Fatalf("窗口过后应恢复注册：%v", err)
	}
}

// S-02：持续匿名注册不能把持久 TOFU 库写满。
func TestRegisterFloodCannotFillIdentityStore(t *testing.T) {
	path := filepath.Join(t.TempDir(), "device_identities.json")
	store, err := identity.Open(path, 8)
	if err != nil {
		t.Fatalf("打开身份存储失败：%v", err)
	}
	reg, _ := newTestRegistry(t, func(o *Options) {
		o.Identity = store
		o.MaxRegisterPerIP = 2
		o.MaxRegisterGlobal = 4
		o.RegisterWindow = time.Hour
	})
	ctx := context.Background()
	accepted := 0
	for index := 0; index < 50; index++ {
		id := DeviceID(fmt.Sprintf("anon-%02d", index))
		_, err := reg.Register(ctx, RegisterRequest{
			DeviceID:   id,
			PubKey:     bytes.Repeat([]byte{byte(index + 1)}, 32),
			PairCode:   testPairCode(id),
			RemoteAddr: "198.51.100.9:1000",
		})
		if err == nil {
			accepted++
			continue
		}
		if !errors.Is(err, protocol.ErrorRateLimited) {
			t.Fatalf("第 %d 次注册错误 = %v，期望 RATE_LIMITED", index, err)
		}
	}
	if accepted != 2 {
		t.Fatalf("单来源限流下成功注册 %d 次，期望 2", accepted)
	}
	if store.Len() != 2 {
		t.Fatalf("身份存储条目 = %d，期望 2", store.Len())
	}
}

// S-03：全局/单设备会话上限、候选上限与空会话 TTL 回收。
func TestSessionTableIsBounded(t *testing.T) {
	ctx := context.Background()
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.MaxSessions = 3
		o.MaxSessionsPerDevice = 2
		o.MaxCandidatesPerSession = 2
		o.SessionTTL = time.Minute
		o.HeartbeatTimeout = time.Hour
	})
	registerDevice(t, reg, "dev-a")
	registerDevice(t, reg, "dev-b")

	connects := []struct {
		sid    SessionID
		device DeviceID
		ok     bool
	}{
		{"sess-a1", "dev-a", true},
		{"sess-a2", "dev-a", true},
		{"sess-a3", "dev-a", false},
		{"sess-b1", "dev-b", true},
		{"sess-b2", "dev-b", false},
	}
	for _, tc := range connects {
		err := reg.Connect(ctx, tc.sid, tc.device, "")
		if tc.ok && err != nil {
			t.Fatalf("%s: %v", tc.sid, err)
		}
		if !tc.ok && err == nil {
			t.Fatalf("%s 超过会话上限必须被拒", tc.sid)
		}
	}
	if got := reg.Stats().Sessions; got != 3 {
		t.Fatalf("会话数 = %d，期望 3", got)
	}

	candidate := func(port uint16) Candidate {
		return Candidate{Addr: "10.0.0.1", Port: port, Proto: "udp"}
	}
	if err := reg.ExchangeCandidate(ctx, "sess-a1", candidate(5000)); err != nil {
		t.Fatalf("候选 1: %v", err)
	}
	if err := reg.ExchangeCandidate(ctx, "sess-a1", candidate(5001)); err != nil {
		t.Fatalf("候选 2: %v", err)
	}
	if err := reg.ExchangeCandidate(ctx, "sess-a1", candidate(5000)); err != nil {
		t.Fatalf("重复候选应幂等：%v", err)
	}
	if err := reg.ExchangeCandidate(ctx, "sess-a1", candidate(5002)); err == nil {
		t.Fatal("会话候选数超过上限必须被拒")
	}

	// 无连接的会话在 TTL 之后回收；设备本身还在（心跳窗口 1h）。
	clock.Advance(2 * time.Minute)
	if removed := reg.Sweep(ctx); removed != 0 {
		t.Fatalf("心跳窗口未到不该清设备，实际 %d", removed)
	}
	if got := reg.Stats().Sessions; got != 0 {
		t.Fatalf("TTL 后空会话应被回收，实际 %d", got)
	}
	if err := reg.Connect(ctx, "sess-a-new", "dev-a", ""); err != nil {
		t.Fatalf("设备应仍在线：%v", err)
	}
}

// S-03：有连接挂着的会话不因 TTL 被回收；连接摘除后才开始计时。
func TestSessionWithPeerSurvivesTTL(t *testing.T) {
	ctx := context.Background()
	reg, clock := newTestRegistry(t, func(o *Options) {
		o.SessionTTL = time.Minute
		o.HeartbeatTimeout = time.Hour
	})
	registerDevice(t, reg, "dev-host")
	viewer := Peer{ID: "p-view", Device: "dev-view"}
	if err := reg.ConnectWithPeer(ctx, ConnectRequest{
		SessionID: "sess-live", Target: "dev-host", Requester: viewer,
	}); err != nil {
		t.Fatalf("ConnectWithPeer: %v", err)
	}
	clock.Advance(2 * time.Minute)
	reg.Sweep(ctx)
	if got := reg.Stats().Sessions; got != 1 {
		t.Fatalf("有连接挂着的会话不该被回收，实际 %d", got)
	}
	reg.DetachPeer(ctx, viewer.ID)
	clock.Advance(2 * time.Minute)
	reg.Sweep(ctx)
	if got := reg.Stats().Sessions; got != 0 {
		t.Fatalf("连接摘除且过 TTL 后会话应被回收，实际 %d", got)
	}
}
