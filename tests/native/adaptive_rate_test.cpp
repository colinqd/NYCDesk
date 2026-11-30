// 拥塞自适应的判据（suite: adaptive_rate）。
//
// 为什么这些断言值得单独钉：这条链路错了的表现都不是崩溃，而是"用户觉得画面怪"——
// 码率降不下来（黑屏）、降了不升（永远糊）、升降来回抖（忽清忽糊）。三种都只能在
// 真机弱网下看到，而真机弱网没法天天复现，所以判据必须在这里被钉死。
//
// 覆盖矩阵：
//   * 没反馈时保持上限（老客户端 = 固定码率，逐字节不变）；
//   * 实测低于目标 85% → 先降码率（降到实测的 80%）；
//   * 码率到底后再降 → 帧率 30→15→10 → 再降 → 分辨率 1920→1280；
//   * interval_ms = 0 的畸形样本必须被忽略（否则会把码率永久压到地板）；
//   * 升档：3 秒内不动、3 秒后先还分辨率、码率不超过上次失败峰值的 80%；
//   * 每一步都留下 step/from/to/reason 供日志使用。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/media/adaptive_rate.hpp"

namespace {

using nycdesk::media::AdaptiveLimits;
using nycdesk::media::AdaptiveRateController;
using nycdesk::media::AdaptiveStepKind;

AdaptiveLimits DefaultLimits() {
  AdaptiveLimits limits;
  limits.max_kbps = 8000;
  limits.min_kbps = 200;
  limits.max_fps = 30;
  limits.source_width = 1920;
  limits.max_width = 0;
  return limits;
}

/**
 * 预热两个样本：控制器用前两个反馈周期只记账不下判断（启动阶段的首个关键帧还没拼完，
 * 拿它当"链路只有 40 kbps"会把码率一上来就按到地板）。所有"指望它马上反应"的用例
 * 都先调它，等价于"会话已经跑了两秒"。
 */
void Warm(nycdesk::media::AdaptiveRateController* controller) {
  for (int index = 0; index < 2; ++index) {
    (void)controller->OnFeedback(2000000ull, 1000, 30, 0, 0, 0);
  }
}

/** 一次反馈：按 kbps 与 1 秒区间造字节数。 */
bool Feed(AdaptiveRateController* controller, std::uint32_t kbps, std::uint64_t now_ms,
          std::uint32_t lost = 0) {
  const std::uint64_t bytes = static_cast<std::uint64_t>(kbps) * 1000ull / 8ull;
  return controller->OnFeedback(bytes, 1000, 30, lost, 0, now_ms);
}

}  // namespace

TEST(adaptive_rate_starts_at_limits) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  CHECK_EQ(controller.target().kbps, 8000u);
  CHECK_EQ(controller.target().fps, 30u);
  CHECK_EQ(controller.target().width, 1920u);
  CHECK(controller.last_step() == AdaptiveStepKind::None);
}

TEST(adaptive_rate_low_sample_degrades_bitrate_first) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 实测 192 kbps（用户家里 WiFi 的真实数字）：目标应立即降到 192*0.8 = 153 → 夹到 200。
  CHECK(controller.OnFeedback(24000, 1000, 30, 0, 0, 0));
  CHECK_EQ(controller.measured_kbps(), 192u);
  CHECK_EQ(controller.target().kbps, 200u);
  // 降的是码率，帧率与分辨率这一拍不动。
  CHECK_EQ(controller.target().fps, 30u);
  CHECK_EQ(controller.target().width, 1920u);
  CHECK(controller.last_step() == AdaptiveStepKind::Bitrate);
  CHECK_EQ(controller.last_from(), 8000u);
  CHECK_EQ(controller.last_to(), 200u);
}

TEST(adaptive_rate_bitrate_lands_on_eighty_percent_of_measured) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 实测 2000 kbps：目标 = 1600，不是"直接跳到实测值"（留 20% 余量给它涨回去）。
  CHECK(controller.OnFeedback(250000, 1000, 30, 0, 0, 0));
  CHECK_EQ(controller.target().kbps, 1600u);
}

TEST(adaptive_rate_degrades_fps_then_resolution) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  const std::uint64_t t = 0;
  // 连续低样本：先把码率打到地板。
  Feed(&controller, 100, t);
  CHECK_EQ(controller.target().kbps, 200u);
  CHECK_EQ(controller.target().fps, 30u);
  // 地板之后仍然不够，但**没丢帧**：帧率不动（桌面静止时码率低是正常的）。
  CHECK(!Feed(&controller, 100, t + 1000));
  CHECK_EQ(controller.target().fps, 30u);
  // 有丢帧（真正的积压证据）→ 帧率 30 → 15。
  CHECK(Feed(&controller, 100, t + 1500, 3));
  CHECK_EQ(controller.target().fps, 15u);
  CHECK(controller.last_step() == AdaptiveStepKind::Fps);
  CHECK_EQ(controller.target().width, 1920u);
  // 再不够 → 15 → 10。
  CHECK(Feed(&controller, 100, t + 2000, 3));
  CHECK_EQ(controller.target().fps, 10u);
  // 帧率到底 → 分辨率 1920 → 1280。
  CHECK(Feed(&controller, 100, t + 3000, 3));
  CHECK_EQ(controller.target().width, 1280u);
  CHECK(controller.last_step() == AdaptiveStepKind::Resolution);
  CHECK_EQ(controller.last_from(), 1920u);
  CHECK_EQ(controller.last_to(), 1280u);
  // 再降 → 960。
  CHECK(Feed(&controller, 100, t + 4000, 3));
  CHECK_EQ(controller.target().width, 960u);
  // 已经在最低档：不再有任何"降"（再降就是没画面）。
  CHECK(!Feed(&controller, 100, t + 5000, 3));
}

TEST(adaptive_rate_ignores_zero_interval) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  CHECK(!controller.OnFeedback(0, 0, 0, 0, 0, 0));
  // 关键：畸形样本不许污染目标，也不许被记成 0 kbps 的实测。
  CHECK_EQ(controller.target().kbps, 8000u);
  CHECK_EQ(controller.measured_kbps(), 0u);
}

TEST(adaptive_rate_warmup_samples_do_not_change_target) {
  AdaptiveRateController controller(DefaultLimits());
  // 头两个样本即使看起来"链路只有 40 kbps"也不许降：那是启动阶段，不是带宽事实。
  CHECK(!controller.OnFeedback(5000ull, 1000, 1, 0, 0, 0));
  CHECK(!controller.OnFeedback(5000ull, 1000, 1, 0, 0, 0));
  CHECK_EQ(controller.target().kbps, 8000u);
  // 第三个样本才是真判据。
  CHECK(controller.OnFeedback(5000ull, 1000, 1, 0, 0, 3000));
  CHECK_EQ(controller.target().kbps, 200u);
}

TEST(adaptive_rate_ignores_empty_interval) {
  AdaptiveRateController controller(DefaultLimits());
  // 一整秒零字节零帧：没有信息，不许当成"带宽 0"（否则控制器会把自己按到地板再抖上来）。
  CHECK(!controller.OnFeedback(0, 1000, 0, 0, 0, 0));
  CHECK_EQ(controller.target().kbps, 8000u);
  CHECK(controller.last_step() == AdaptiveStepKind::None);
}

TEST(adaptive_rate_improves_slowly_and_restores_resolution_first) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 降到 960 宽 + 10fps。
  for (std::uint64_t t = 0; t <= 4000; t += 1000) {
    Feed(&controller, 100, t, 3);
  }
  CHECK_EQ(controller.target().width, 960u);
  CHECK_EQ(controller.target().fps, 10u);
  // 链路恢复：实测远高于目标。3 秒观察窗内一次都不许动。
  CHECK(!Feed(&controller, 5000, 5000));    // 距上次变化 1.0s
  CHECK(!Feed(&controller, 5000, 6500));    // 2.5s：仍然不许动
  CHECK_EQ(controller.target().width, 960u);
  // 满 3 秒后：先还分辨率，而不是先涨码率。
  CHECK(Feed(&controller, 5000, 7000));
  CHECK_EQ(controller.target().width, 1280u);
  CHECK(controller.last_step() == AdaptiveStepKind::Resolution);
}

TEST(adaptive_rate_bitrate_upgrade_caps_at_eighty_percent_of_peak) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 8000 → 实测 2000 时降到 1600（峰值记 8000）。
  Feed(&controller, 2000, 0);
  CHECK_EQ(controller.target().kbps, 1600u);
  // 长时间余量充足：升档一次 +25%，但绝不允许一次跳回 8000。
  std::uint64_t t = 3000;
  for (int index = 0; index < 6; ++index) {
    Feed(&controller, 8000, t);
    t += 3000;
  }
  CHECK(controller.target().kbps > 1600u);
  CHECK(controller.target().kbps <= 6400u);   // 8000 * 0.8
}

TEST(adaptive_rate_loss_reason_is_distinguishable) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  CHECK(controller.OnFeedback(1000, 1000, 30, 3, 40, 0));
  // 有丢帧时 reason=loss（事后要能分开"链路挤"与"链路丢"）。
  CHECK(std::string(controller.last_reason()) == "loss");
}
