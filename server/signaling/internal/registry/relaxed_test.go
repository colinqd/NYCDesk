package registry

import (
	"context"
	"errors"
	"fmt"
	"testing"

	"nycdesk/signaling/internal/protocol"
)

// 本文件覆盖「单来源失败限流」的临时放行开关（DisableFailLimit）及其**默认行为不变**。
//
// 配对码有效期那个开关已经不在了：rev 19 起服务端不再生成随机码，而自设码本来就没有
// 到期时间 —— 留一个只能设成"永不"的 TTL 开关，等于给运维一个骗人的旋钮。
//
// 为什么默认行为要单独写回归：开关的实现方式是「让某个判据短路」，
// 最容易出的错是短路写反了方向 —— 放开的那侧仍然被拦（用户当场就发现），
// 或者收紧的那侧跟着一起放开（谁也不发现）。前者有开关用例就够，后者必须有回归。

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
