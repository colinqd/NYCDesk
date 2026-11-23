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

func TestSweepRemovesExpiredPairCodeButKeepsLiveDevice(t *testing.T) {
	reg, clock := newTestRegistry(t, func(options *Options) {
		options.PairCodeTTL = time.Minute
		options.HeartbeatTimeout = time.Hour
	})
	reply := registerDevice(t, reg, "dev-a")

	clock.Advance(2 * time.Minute) // 码过期，但设备因心跳超时 1h 还活着
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("设备不该被清理，实际 %d", removed)
	}
	assertPairCodeInvalid(t, reg, reply.PairCode, "过期码被 Sweep 删除后")
	// 设备本身还在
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
