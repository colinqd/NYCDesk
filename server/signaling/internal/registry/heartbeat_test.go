package registry

import (
	"context"
	"errors"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
)

func TestHeartbeatTimeoutComesFromProtocol(t *testing.T) {
	// 3s × 3 = 9s：改协议常量时这里会跟着变，不存在第二处 9s。
	expected := time.Duration(protocol.HeartbeatMs) * time.Millisecond * time.Duration(protocol.HeartbeatMiss)
	if got := heartbeatTimeoutFromProtocol(); got != expected {
		t.Fatalf("心跳超时应为 %v，实际 %v", expected, got)
	}
	if expected != 9*time.Second {
		t.Fatalf("协议常量应为 9s，实际 %v（协议改了吗？）", expected)
	}
}

func TestSweepKeepsDeviceWithRecentHeartbeat(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")

	for round := 0; round < 3; round++ {
		clock.Advance(6 * time.Second)
		if err := reg.Heartbeat(context.Background(), "dev-a"); err != nil {
			t.Fatalf("第 %d 轮心跳失败：%v", round, err)
		}
		if removed := reg.Sweep(context.Background()); removed != 0 {
			t.Fatalf("第 %d 轮心跳后不该清理，实际 %d", round, removed)
		}
	}
}

func TestSweepKeepsPresetCodeWhileDeviceAlive(t *testing.T) {
	reg, clock := newTestRegistry(t, func(options *Options) {
		options.HeartbeatTimeout = time.Hour
	})
	reply := registerDevice(t, reg, "dev-a")

	// rev 19：配对码没有到期时间，Sweep 只按设备心跳判定。
	// 这里把时钟推得很远，证明"不会因为时间流逝而丢码"。
	clock.Advance(30 * 24 * time.Hour)
	// 设备按心跳判活：先补一次心跳，否则被清掉的是设备而不是码（那就测错对象了）。
	if err := reg.Heartbeat(context.Background(), "dev-a"); err != nil {
		t.Fatalf("心跳失败：%v", err)
	}
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("设备不该被清理，实际 %d", removed)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{Code: reply.PairCode, RemoteAddr: "203.0.113.99:9000"}); err != nil {
		t.Fatalf("自设码不该被 Sweep 删掉：%v", err)
	}
	if err := reg.Heartbeat(context.Background(), "dev-a"); err != nil {
		t.Fatalf("设备不该被清理：%v", err)
	}
}

func TestSweepRemovesOnlyTimedOutDevices(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-old")
	clock.Advance(6 * time.Second)
	registerDevice(t, reg, "dev-new")
	clock.Advance(4 * time.Second) // dev-old 10s（超时），dev-new 4s（活着）

	if removed := reg.Sweep(context.Background()); removed != 1 {
		t.Fatalf("应只清理 1 个设备，实际 %d", removed)
	}
	if err := reg.Heartbeat(context.Background(), "dev-new"); err != nil {
		t.Fatalf("新设备应存活：%v", err)
	}
	if err := reg.Heartbeat(context.Background(), "dev-old"); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("老设备应已被清理（DEVICE_OFFLINE），实际 %v", err)
	}
}

func TestSweepRemovesSessionsOwnedBySweptDevice(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	if err := reg.Connect(context.Background(), "sess-1", "dev-a", ""); err != nil {
		t.Fatalf("Connect 失败：%v", err)
	}

	clock.Advance(10 * time.Second)
	reg.Sweep(context.Background())

	if err := reg.ExchangeCandidate(context.Background(), "sess-1", Candidate{Addr: "1.1.1.1", Port: 1}); !errors.Is(err, protocol.ErrorDeviceOffline) {
		t.Fatalf("设备被清理后会话也应消失，实际 %v", err)
	}
}

func TestSweepIsIdempotent(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	clock.Advance(10 * time.Second)

	if removed := reg.Sweep(context.Background()); removed != 1 {
		t.Fatalf("首次 Sweep 应清理 1 个，实际 %d", removed)
	}
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("重复 Sweep 应为 0，实际 %d", removed)
	}
}

func TestSweepHonoursCancelledContext(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	registerDevice(t, reg, "dev-a")
	clock.Advance(10 * time.Second)

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if removed := reg.Sweep(ctx); removed != 0 {
		t.Fatalf("ctx 已取消时 Sweep 应直接返回 0，实际 %d", removed)
	}
}
