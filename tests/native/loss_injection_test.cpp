// 确定性丢包下的丢包判据（suite: loss_injection）。
//
// Captain 2026-12-01 要求：不许用 `tc netem`（会牵扯 Linux 构建），改成**测试二进制里的
// 确定性丢包注入** —— 每 N 个媒体包丢 1 个、固定种子，不碰产品代码、不碰输入通道。
//
// 这里钉两件事：
//   1. 丢包只由**序号跳空**变成 lost（组帧器的超时/溢出不会冒充成链路丢包）；
//   2. 只有 lost 参与 adaptive：2% 丢包下该降就降，恢复后该升就升。
//      如果哪天有人把判据改回"按本端时钟推期望值"，第 1 条会红在第 3 个断言上。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/media/adaptive_rate.hpp"
#include "nycdesk/media/feedback_gate.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "recording_channel.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::media::AdaptiveLimits;
using nycdesk::media::AdaptiveRateController;
using nycdesk::media::FeedbackGateInput;
using nycdesk::media::GateFeedback;
using nycdesk::media::VideoReceiver;

AdaptiveLimits Limits() {
  AdaptiveLimits limits;
  limits.max_kbps = 8000;
  limits.min_kbps = 200;
  limits.max_fps = 30;
  limits.source_width = 1920;
  return limits;
}

}  // namespace

TEST(loss_injection_two_percent_lost_is_gap_only) {
  // 100 帧、每 50 个媒体包丢 1 个（= 2%），固定规则、不用随机数：
  // 丢掉的帧数必须是**精确**可数的，否则"2% 丢包"这个前提就是猜的。
  constexpr std::uint32_t kFrames = 100;
  constexpr std::uint32_t kDropEvery = 50;
  VideoReceiver receiver;
  nycdesk_test::RecordingChannel channel;
  std::uint32_t dropped = 0;
  for (std::uint32_t id = 0; id < kFrames; ++id) {
    channel.messages.clear();
    nycdesk_test::EncodeSingleFragmentFrame(&channel, id, id == 0);
    // 丢 50 与 100，但 100 是最后一帧（没有后继帧，序号不跳），所以只丢 50 这一次
    // 会被判成 lost —— 下面两个断言正好覆盖这两种情形。
    const bool drop = (id > 0) && (id % kDropEvery == 0) && (id + 1 < kFrames);
    if (drop) {
      ++dropped;
      continue;
    }
    for (const std::vector<std::uint8_t>& message : channel.messages) {
      (void)receiver.Push(MakeSpan(message.data(), message.size()));
    }
    while (receiver.TakeFrame(nullptr, nullptr)) {
    }
  }
  const nycdesk::media::VideoRecvStats stats = receiver.stats();
  CHECK_EQ(dropped, 1u);
  // 序号跳空判据：只丢了 50 号，51 号到达时看到跳空 → lost = 1。
  CHECK_EQ(stats.lost, 1u);
  // 生产读的是桌面单路（`video_rx lost=` 与码率反馈），所以同一件事必须从那一格也读得到。
  // 只断言全量曾经让「lost 只写全量、生产读单路」这个 bug 全绿通过（2026-12-13 B2）。
  CHECK_EQ(receiver.stream_stats(0).lost, 1u);
  // 组帧器没有"开始收但没收完"的帧：丢包是整帧没到，不是残帧。
  CHECK_EQ(stats.late_dropped, 0u);
}

TEST(loss_injection_feeds_adaptive_only_through_gate) {
  // 2% 丢包 + 真在发帧：样本不许被门挡掉，控制器要按 loss 降档。
  AdaptiveRateController controller(Limits());
  for (int index = 0; index < 2; ++index) {
    (void)controller.OnFeedback(2000000ull, 1000, 30, 0, 0, 0);   // 预热
  }
  FeedbackGateInput input;
  input.submitted_in_window = 30;
  input.lost_frames = 1;   // 30 帧里丢 1 帧 ≈ 3%，与 2% 同量级
  const auto gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.evidence, 1u);
  CHECK(controller.OnFeedback(250000ull, 1000, 30, gate.evidence, 0, 1000));
  CHECK(controller.target().kbps < 8000u);

  // 丢包消失（同一档分辨率、码率有余量）：3 秒观察窗之后必须能升回去。
  std::uint64_t now = 2000;
  bool improved = false;
  for (int index = 0; index < 8 && !improved; ++index) {
    now += 3000;
    improved = controller.OnFeedback(2000000ull, 1000, 30, 0, 0, now);
  }
  CHECK(improved);
}

TEST(loss_injection_idle_is_not_loss) {
  // 纯空闲（完全没有包）：lost 必须恒为 0 —— 这是「静止桌面被降档」的病根所在。
  VideoReceiver receiver;
  const nycdesk::media::VideoRecvStats stats = receiver.stats();
  CHECK_EQ(stats.lost, 0u);
  FeedbackGateInput input;
  input.idle_ms = 900;
  const auto gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK_EQ(gate.evidence, 0u);
}
