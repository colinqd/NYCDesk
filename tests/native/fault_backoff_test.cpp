// FaultBackoff 单测：阈值、指数退避、健康清零。
//
// 全部用 FakeClock 推进，不 sleep：这三个判据正是「捕获掉了之后会话是自愈还是永久定格」
// 的分界，时间相关的用例一旦 flaky，等于没有这条护栏。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/common/fault_backoff.hpp"

namespace {

using nycdesk::FaultBackoff;
using nycdesk::FaultBackoffPolicy;

struct Rig {
  nycdesk::FakeClock clock;
  FaultBackoff backoff;

  explicit Rig(FaultBackoffPolicy policy = FaultBackoffPolicy{})
      : backoff(policy, clock) {}

  void AdvanceMs(std::uint64_t ms) { clock.AdvanceMs(ms); }
};

}  // namespace

// 单帧故障不触发重建：一次 BitBlt 失败/一次 ACCESS_LOST 抖动在真机上会自己好，
// 为此丢掉整份复制会话不划算。
TEST(fault_backoff_single_fault_waits) {
  Rig rig;
  CHECK(!rig.backoff.NoteFault());
  CHECK_EQ(rig.backoff.faults(), static_cast<std::uint32_t>(1));
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(0));
}

// 连续两帧坏 → 立刻尝试恢复（第一次尝试不受退避窗口约束）。
TEST(fault_backoff_second_fault_retries_immediately) {
  Rig rig;
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(1));
}

// 尝试过之后，窗口内不来第二发：30fps 下不能变成每秒 30 次 Initialize。
TEST(fault_backoff_window_blocks_immediate_retry) {
  FaultBackoffPolicy policy;
  policy.first_retry_ms = 250;
  Rig rig(policy);
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());
  CHECK(!rig.backoff.NoteFault());  // 同一毫秒内的第三帧：窗口内，不动手
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(1));
  rig.AdvanceMs(249);
  CHECK(!rig.backoff.NoteFault());
  rig.AdvanceMs(2);  // 累计 251ms > 第 1 次尝试后的 250ms 窗口
  CHECK(rig.backoff.NoteFault());
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(2));
}

// 一直坏着 → 间隔翻倍（指数退避），但封顶。
TEST(fault_backoff_delay_doubles_and_caps) {
  FaultBackoffPolicy policy;
  policy.first_retry_ms = 100;
  policy.max_retry_ms = 400;
  Rig rig(policy);
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());  // 第 1 次尝试：本次窗口 100ms，之后翻倍到 200ms
  CHECK_EQ(rig.backoff.retry_delay_ms(), static_cast<std::uint32_t>(200));
  rig.AdvanceMs(200);
  CHECK(rig.backoff.NoteFault());  // 第 2 次尝试，下一次 400ms
  CHECK_EQ(rig.backoff.retry_delay_ms(), static_cast<std::uint32_t>(400));
  rig.AdvanceMs(400);
  CHECK(rig.backoff.NoteFault());  // 第 3 次尝试，封顶 400ms
  CHECK_EQ(rig.backoff.retry_delay_ms(), static_cast<std::uint32_t>(400));
  rig.AdvanceMs(1000);
  CHECK(rig.backoff.NoteFault());
  CHECK_EQ(rig.backoff.retry_delay_ms(), static_cast<std::uint32_t>(400));
}

// 恢复成功 → 计数与退避都回到起点。少这一步的后果是「恢复过一次的会话之后每次故障
// 都要等最长的窗口」，而故障恰恰是成串来的。
TEST(fault_backoff_healthy_resets) {
  FaultBackoffPolicy policy;
  policy.first_retry_ms = 100;
  Rig rig(policy);
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());
  rig.AdvanceMs(500);
  CHECK(rig.backoff.NoteFault());
  rig.backoff.NoteHealthy();
  CHECK_EQ(rig.backoff.faults(), static_cast<std::uint32_t>(0));
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(0));
  CHECK_EQ(rig.backoff.retry_delay_ms(), static_cast<std::uint32_t>(100));
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());  // 重新计数：第二次故障仍然立刻重试
}

// DueNow 是纯查询：不推进计数、不改窗口（主循环每拍都可以问一次）。
TEST(fault_backoff_due_now_is_pure) {
  Rig rig;
  CHECK(rig.backoff.DueNow());  // 从未尝试：随时可以
  CHECK(rig.backoff.DueNow());
  CHECK_EQ(rig.backoff.attempts(), static_cast<std::uint32_t>(0));
  CHECK(!rig.backoff.NoteFault());
  CHECK(rig.backoff.NoteFault());
  const std::uint32_t attempts = rig.backoff.attempts();
  CHECK(!rig.backoff.DueNow());
  CHECK_EQ(rig.backoff.attempts(), attempts);
}
