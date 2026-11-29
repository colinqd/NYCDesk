package registry

import (
	"context"
	"errors"
	"fmt"
	"testing"
	"time"

	"nycdesk/signaling/internal/protocol"
)

// 本文件覆盖两个「临时放行」开关（PairCodeNoExpiry / DisableFailLimit）及其**默认行为不变**。
//
// 为什么默认行为要单独写回归：两个开关的实现方式都是「让某个判据短路」，
// 最容易出的错是短路写反了方向 —— 放开的那侧仍然被拦（用户当场就发现），
// 或者收紧的那侧跟着一起放开（谁也不发现）。前者有开关用例就够，后者必须有回归。

// TestPairCodeNeverExpiresWhenExpiryDisabled 证明 TTL 开关打开后，配对码在远超默认窗口之后仍可用。
func TestPairCodeNeverExpiresWhenExpiryDisabled(t *testing.T) {
	reg, clock := newTestRegistry(t, func(options *Options) {
		options.PairCodeNoExpiry = true
	})
	reply := registerDevice(t, reg, "dev-never")
	if !reply.ExpiresAt.IsZero() {
		t.Fatalf("永不过期的码不该有失效时刻，实际 %v", reply.ExpiresAt)
	}

	// 24 小时：默认 TTL 是 10 分钟，144 个窗口之外。
	//
	// 先心跳一次再清扫：设备离线也会被 Sweep 收走（心跳超时是 9s），
	// 那是设备维度的事，与本开关无关 —— 不补这一跳，用例就变成"在测心跳超时"。
	clock.Advance(24 * time.Hour)
	if err := reg.Heartbeat(context.Background(), "dev-never"); err != nil {
		t.Fatalf("心跳失败：%v", err)
	}
	if removed := reg.Sweep(context.Background()); removed != 0 {
		t.Fatalf("清扫不得删掉仍在线的永不过期设备，实际删了 %d 条", removed)
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{
		Code:       reply.PairCode,
		RemoteAddr: "203.0.113.201:9000",
	}); err != nil {
		t.Fatalf("关闭有效期后该码应仍可查询：%v", err)
	}
}

// TestPairCodeDefaultTTLStillExpires 是默认值的回归：没开开关时 10 分钟后必须过期。
func TestPairCodeDefaultTTLStillExpires(t *testing.T) {
	reg, clock := newTestRegistry(t, nil)
	reply := registerDevice(t, reg, "dev-default-ttl")
	if reply.ExpiresAt.IsZero() {
		t.Fatal("默认配置下配对码必须有失效时刻")
	}

	clock.Advance(DefaultPairCodeTTL + time.Second)
	if _, err := reg.Lookup(context.Background(), LookupRequest{
		Code:       reply.PairCode,
		RemoteAddr: "203.0.113.202:9000",
	}); !errors.Is(err, protocol.ErrorPairCodeExpired) {
		t.Fatalf("默认 TTL 过后应返回 PAIR_CODE_EXPIRED，实际 %v", err)
	}
}

// TestLookupFailLimitDisabledAllowsRepeatedFailures 证明限流关闭后连续失败不会升级成 RATE_LIMITED。
//
// 每次换一个码值：单码节流（codeAttemptGuard）是另一个维度，本用例要隔离的是 IP 限流。
func TestLookupFailLimitDisabledAllowsRepeatedFailures(t *testing.T) {
	reg, _ := newTestRegistry(t, func(options *Options) {
		options.DisableFailLimit = true
	})
	const requester = "203.0.113.203:9000"
	for attempt := 0; attempt < 20; attempt++ {
		code := PairCode(fmt.Sprintf("%06d", 100000+attempt))
		_, err := reg.Lookup(context.Background(), LookupRequest{Code: code, RemoteAddr: requester})
		if !errors.Is(err, protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次失败应仍是 PAIR_CODE_INVALID，实际 %v", attempt+1, err)
		}
	}
}

// TestLookupFailLimitDefaultStillBlocks 是限流默认值的回归：11 次（默认上限 10）必须被拒。
func TestLookupFailLimitDefaultStillBlocks(t *testing.T) {
	reg, _ := newTestRegistry(t, nil)
	const requester = "203.0.113.204:9000"
	for attempt := 0; attempt < DefaultMaxFailPerIP; attempt++ {
		code := PairCode(fmt.Sprintf("%06d", 200000+attempt))
		if _, err := reg.Lookup(context.Background(), LookupRequest{Code: code, RemoteAddr: requester}); !errors.Is(err, protocol.ErrorPairCodeInvalid) {
			t.Fatalf("第 %d 次应仍是 PAIR_CODE_INVALID，实际 %v", attempt+1, err)
		}
	}
	if _, err := reg.Lookup(context.Background(), LookupRequest{
		Code:       "300000",
		RemoteAddr: requester,
	}); !errors.Is(err, protocol.ErrorRateLimited) {
		t.Fatalf("超过默认上限应返回 RATE_LIMITED，实际 %v", err)
	}
}
