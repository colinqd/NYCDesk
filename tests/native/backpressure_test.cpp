// 视频积压预算与在途关键帧折算（suite: backpressure，NYCD-414）。
//
// 为什么在这里钉死：积压判据把「在途字节 ÷ 实测速率」折成毫秒，而实测速率是**内容码率**。
// 静态桌面 30fps 下内容码率只有 ~2 Mbps，一颗 228 KB 的 IDR 会被折成 800+ ms 积压，
// 超过 250 ms 预算，把自适应一路按到地板；同时 feedback_link_kbps 曾存 bps 而
// VideoBacklogLimit 按 kbps 算，限值被放大 1000 倍（2 Mbps 链路上 66 MB 而不是 66 KB），
// 「在途超过 250ms 就丢新帧」从未生效。两条都是单位/口径错，错了不会崩，只会让判据静默失效。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/backlog_budget.hpp"
#include "nycdesk/session/backpressure.hpp"

namespace {

using nycdesk::media::kVideoBacklogBudgetMs;
using nycdesk::session::BacklogRateKbps;
using nycdesk::session::InflightFrameTracker;
using nycdesk::session::InflightKeyframeTracker;
using nycdesk::session::VideoBacklogBytes;
using nycdesk::session::VideoBacklogLimit;
using nycdesk::session::VideoBacklogMs;

}  // namespace

TEST(backpressure_backlog_limit_and_ms_share_one_unit) {
  // 限值（字节）折回毫秒必须正好是共享预算 250ms：两个函数一个按 kbps 算字节、一个按
  // kbps 算毫秒，单位对不上时这条会以 1000 倍差红掉（旧实现 VideoBacklogMs 用 ×8000）。
  for (const std::uint32_t kbps : {400u, 1700u, 2300u, 8000u}) {
    const std::size_t limit = VideoBacklogLimit(kbps);
    CHECK_EQ(VideoBacklogMs(limit, kbps), kVideoBacklogBudgetMs);
  }
  CHECK_EQ(VideoBacklogLimit(8000u), static_cast<std::size_t>(250000u));
  // 100 KB 在 8 Mbps 上是 102.4ms，不是 102400ms。
  CHECK_EQ(VideoBacklogMs(100u * 1024u, 8000u), 102u);
  // 速率未知（还没收到反馈）时返回 0 = "没法判"，不造证据。
  CHECK_EQ(VideoBacklogMs(1000000u, 0u), 0u);
}

TEST(backpressure_backlog_rate_is_target_floor) {
  // 内容码率低（静止桌面 323 kbps）且发送侧没有背压时不能拿它当积压折算速率：
  // 250ms 预算会小于一帧。目标码率是下限；实收高于目标（链路真的更快）时才采用实收。
  CHECK_EQ(BacklogRateKbps(0u, 4000u, false, 0u), 4000u);
  CHECK_EQ(BacklogRateKbps(323u, 4000u, false, 0u), 4000u);
  CHECK_EQ(BacklogRateKbps(323u, 1700u, false, 0u), 1700u);
  CHECK_EQ(BacklogRateKbps(6000u, 4000u, false, 0u), 6000u);
}

TEST(backpressure_slow_link_backpressure_uses_measured_rate) {
  // NYCD-511 M2：24 KB/s = 192 kbps 链路上发送侧已背压时，若仍拿目标 4000 当下限，
  // 250ms 积压预算会被放大成 125 KB（5.2 秒）、VideoBacklogMs 少报 9 倍以上。
  // 背压时必须回落到实测链路速率：192 kbps → 250ms 预算 6 KB。
  const std::uint32_t kbps = BacklogRateKbps(192u, 4000u, /*send_backpressured=*/true, 192u);
  CHECK_EQ(kbps, 192u);
  CHECK_EQ(VideoBacklogLimit(kbps), static_cast<std::size_t>(6000u));
  CHECK_EQ(VideoBacklogMs(12000u, kbps), 500u);
  // 没有主控端反馈时用 SendQueue 自己实测的发送速率。
  CHECK_EQ(BacklogRateKbps(0u, 4000u, true, 192u), 192u);
  // 快链路背压：实测值高于目标时仍以实测为准。
  CHECK_EQ(BacklogRateKbps(6000u, 4000u, true, 5000u), 6000u);
  // 静止内容、无发送侧背压时保持目标码率下限（不被 323 kbps 内容码率压小预算）。
  CHECK_EQ(BacklogRateKbps(192u, 4000u, false, 192u), 4000u);
}

TEST(backpressure_inflight_keyframe_subtracts_only_unsent_bytes) {
  InflightKeyframeTracker tracker;
  CHECK_EQ(tracker.InflightBytes(1000u), static_cast<std::size_t>(0u));
  tracker.Record(228000u, 1000000u);
  CHECK_EQ(tracker.InflightBytes(1000000u), static_cast<std::size_t>(228000u));
  // 已发 50 KB：还剩 178 KB 在途（视频道 FIFO，先发出去的一定是关键帧的分片）。
  CHECK_EQ(tracker.InflightBytes(1050000u), static_cast<std::size_t>(178000u));
  // 整颗发完（含之后 P 帧的字节）：不再扣。
  CHECK_EQ(tracker.InflightBytes(1228000u), static_cast<std::size_t>(0u));
  CHECK_EQ(tracker.InflightBytes(1500000u), static_cast<std::size_t>(0u));
  // 第二颗关键帧覆盖第一颗：两颗同时在途本身就是真积压，旧的那颗不再扣（保守）。
  tracker.Record(100000u, 0u);
  tracker.Record(200000u, 50000u);
  CHECK_EQ(tracker.InflightBytes(50000u), static_cast<std::size_t>(200000u));
  tracker.Reset();
  CHECK_EQ(tracker.InflightBytes(50000u), static_cast<std::size_t>(0u));
}

TEST(backpressure_inflight_frame_tracks_head_not_newest) {
  InflightFrameTracker tracker;
  tracker.Enqueue(3000u);  // 队头大帧（瞬变 P 帧）
  tracker.Enqueue(1200u);  // 后面压着小帧
  CHECK_EQ(tracker.InflightBytes(0u), static_cast<std::size_t>(3000u));
  // 队头发了 1000B：还在途 2000B；积压只算后面那 1200B，不是把大帧算成积压。
  CHECK_EQ(tracker.InflightBytes(1000u), static_cast<std::size_t>(2000u));
  // 队头发完：队头换成第二颗，积压归零。
  CHECK_EQ(tracker.InflightBytes(3000u), static_cast<std::size_t>(1200u));
  CHECK_EQ(tracker.InflightBytes(4200u), static_cast<std::size_t>(0u));
  // 连续两颗大帧：第一颗发完前第二颗不算队头；全发完归零。
  tracker.Enqueue(2000u);
  tracker.Enqueue(1000u);
  CHECK_EQ(tracker.InflightBytes(4200u), static_cast<std::size_t>(2000u));
  CHECK_EQ(tracker.InflightBytes(5200u), static_cast<std::size_t>(1000u));
  tracker.Reset();
  CHECK_EQ(tracker.InflightBytes(9000u), static_cast<std::size_t>(0u));
}

TEST(backpressure_backlog_bytes_excludes_inflight_keyframe) {
  // 队列里只有一颗 228 KB 关键帧：扣完是 0，折算 0ms（不是 800+ms 的假积压）。
  CHECK_EQ(VideoBacklogBytes(228000u, 228000u), static_cast<std::size_t>(0u));
  CHECK_EQ(VideoBacklogMs(VideoBacklogBytes(228000u, 228000u), 2100u), 0u);
  // 关键帧后面还压着 22 KB 的 P 帧：只剩 P 帧的 83ms，不再把关键帧算进去。
  CHECK_EQ(VideoBacklogBytes(250000u, 228000u), static_cast<std::size_t>(22000u));
  CHECK_EQ(VideoBacklogMs(VideoBacklogBytes(250000u, 228000u), 2100u), 83u);
  // 在途关键帧比队列还大（快照滞后/刚发完）：夹到 0，不许下溢成天文数字。
  CHECK_EQ(VideoBacklogBytes(1000u, 228000u), static_cast<std::size_t>(0u));
}
