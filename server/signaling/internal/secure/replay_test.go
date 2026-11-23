package secure

import (
	"testing"
	"time"
)

// movableClock 可推进的时钟（重放窗口的 TTL 必须能确定性验证）。
type movableClock struct{ current time.Time }

func newMovableClock() (*movableClock, func(time.Duration)) {
	clock := &movableClock{current: time.Date(2026, 1, 2, 3, 4, 5, 0, time.UTC)}
	return clock, func(delta time.Duration) { clock.current = clock.current.Add(delta) }
}

func (c *movableClock) now() time.Time { return c.current }

func TestReplayGuardAcceptsMonotonicSequences(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	for seq := uint64(0); seq < 200; seq++ {
		if !guard.Accept("session-a", seq) {
			t.Fatalf("单调递增的 seq=%d 被误判为重放", seq)
		}
	}
}

func TestReplayGuardRejectsDuplicates(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	if !guard.Accept("session-b", 7) {
		t.Fatal("首包必须接受")
	}
	if guard.Accept("session-b", 7) {
		t.Fatal("完全重复的 seq 必须拒绝")
	}
	// 前进后再回头看旧序号：从未出现过的窗口内序号要接受（乱序容忍），
	// 已经出现过的必须拒绝。
	if !guard.Accept("session-b", 9) {
		t.Fatal("更大的 seq 必须接受")
	}
	if !guard.Accept("session-b", 8) {
		t.Fatal("窗口内首次出现的 8 必须接受（乱序到达不是重放）")
	}
	if guard.Accept("session-b", 8) {
		t.Fatal("第二次出现的 8 必须拒绝")
	}
	if guard.Accept("session-b", 7) {
		t.Fatal("已经出现过的 7 必须拒绝")
	}
}

func TestReplayGuardAcceptsFirstSightingInsideWindow(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	if !guard.Accept("session-c", 10) {
		t.Fatal("首包必须接受")
	}
	// 乱序到达但从未见过：必须接受（TCP 有序，但应用层重发会导致乱序）。
	if !guard.Accept("session-c", 8) {
		t.Fatal("窗口内首次出现的旧序号必须接受（乱序容忍）")
	}
	if guard.Accept("session-c", 8) {
		t.Fatal("第二次出现同一序号必须拒绝")
	}
}

func TestReplayGuardRejectsBeyondWindow(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	if !guard.Accept("session-d", ReplayWindowBits+10) {
		t.Fatal("首包必须接受")
	}
	// 落后超过窗口宽度 ⇒ 无法判断是否重复 ⇒ 保守拒绝。
	if guard.Accept("session-d", 1) {
		t.Fatal("落后超过窗口宽度的序号必须拒绝（无法判定是否重放）")
	}
	// 恰好等于窗口宽度也算出界（窗口内最大跨度是 63）。
	if guard.Accept("session-d", ReplayWindowBits+10-ReplayWindowBits) {
		t.Fatal("跨度等于窗口宽度的序号同样必须拒绝")
	}
}

func TestReplayGuardResetsAfterTTL(t *testing.T) {
	clock, advance := newMovableClock()
	guard := NewReplayGuard(2*time.Minute, clock.now)

	if !guard.Accept("session-e", 5) {
		t.Fatal("首包必须接受")
	}
	if guard.Accept("session-e", 5) {
		t.Fatal("重复序号必须拒绝")
	}
	// TTL 未到：仍然拒绝。
	advance(time.Minute)
	if guard.Accept("session-e", 5) {
		t.Fatal("TTL 未到期时重复序号必须拒绝")
	}
	// TTL 到期：记录作废，等价于新连接（跨连接重放由重连重新握手覆盖）。
	advance(2 * time.Minute)
	if !guard.Accept("session-e", 5) {
		t.Fatal("TTL 到期后同一序号应视为新连接的首包")
	}
}

func TestReplayGuardIsolatesKeys(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	if !guard.Accept("session-f", 3) {
		t.Fatal("首包必须接受")
	}
	// 另一个 key 用同样的 seq 必须互不影响。
	if !guard.Accept("session-g", 3) {
		t.Fatal("不同 key 的相同 seq 必须各自独立计数")
	}
	if guard.Accept("session-f", 3) {
		t.Fatal("session-f 的重复序号仍必须拒绝")
	}
	if guard.Len() != 2 {
		t.Fatalf("应跟踪 2 个 key，实际 %d", guard.Len())
	}
}

func TestReplayGuardRejectsEmptyKey(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	if guard.Accept("", 1) {
		t.Fatal("空 key 必须拒绝（没有 key 就无法定位窗口）")
	}
}

// TestReplayGuardZeroValueIsUsable 保证 `&ReplayGuard{}` 不会 panic。
//
// 冻结签名给的是 `type ReplayGuard struct{ ttl; now }`，没有构造函数；
// 调用方（或未来的 P1-4）很可能直接声明零值。零值可用比"必须先 New"更安全。
func TestReplayGuardZeroValueIsUsable(t *testing.T) {
	var guard ReplayGuard
	if !guard.Accept("session-h", 1) {
		t.Fatal("零值 ReplayGuard 必须可用")
	}
	if guard.Accept("session-h", 1) {
		t.Fatal("零值 ReplayGuard 也必须能识别重放")
	}
}

func TestReplayGuardEvictsWhenFull(t *testing.T) {
	guard := NewReplayGuard(time.Minute, nil)
	guard.maxKeys = 4
	for index := 0; index < 20; index++ {
		key := string(rune('a' + index))
		if !guard.Accept(key, 1) {
			t.Fatalf("第 %d 个 key 被拒绝：淘汰策略失效（会变成廉价的拒绝服务）", index)
		}
	}
	if guard.Len() > guard.maxKeys {
		t.Fatalf("窗口表超过上限：len=%d max=%d", guard.Len(), guard.maxKeys)
	}
	// 被淘汰的 key 重新出现时按"新连接"处理——这是可接受的降级，
	// 但绝不能因此突破表上限。
	_ = guard.Accept("a", 1)
	if guard.Len() > guard.maxKeys {
		t.Fatalf("重新接纳后超上限：len=%d max=%d", guard.Len(), guard.maxKeys)
	}
}

func TestReplayGuardSweepsExpiredOnAdmission(t *testing.T) {
	clock, advance := newMovableClock()
	guard := NewReplayGuard(time.Minute, clock.now)
	guard.maxKeys = 2
	if !guard.Accept("k1", 1) {
		t.Fatal("首包必须接受")
	}
	advance(2 * time.Minute) // k1 过期
	// 新 key 到来时应先清理过期条目（腾出空间），而不是淘汰仍然新鲜的条目。
	if !guard.Accept("k2", 1) || !guard.Accept("k3", 1) {
		t.Fatal("过期清理后应能继续接纳新 key")
	}
	if guard.Len() > guard.maxKeys {
		t.Fatalf("清理后仍超上限：len=%d", guard.Len())
	}
}
