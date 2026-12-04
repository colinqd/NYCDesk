// 拥塞自适应的判据（suite: adaptive_rate）。
//
// 为什么这些断言值得单独钉：这条链路错了的表现都不是崩溃，而是"用户觉得画面怪"——
// 码率降不下来（黑屏）、降了不升（永远糊）、升降来回抖（忽清忽糊）。三种都只能在
// 真机弱网下看到，而真机弱网没法天天复现，所以判据必须在这里被钉死。
//
// 覆盖矩阵（2026-12-03 按现场改写，见下）：
//   * 没反馈时保持上限（老客户端 = 固定码率，逐字节不变）；
//   * **内容便宜不是拥塞**：实测远低于目标、但没有任何拥塞证据 → 目标一个数都不许动；
//   * 有拥塞证据 → 先降码率（降到实测的 80%）；
//   * 码率到底后继续有证据 → 帧率 30→15→10 → 再降 → 分辨率 1920→1280→960；
//   * interval_ms = 0 的畸形样本必须被忽略；
//   * 升档：没有拥塞证据时 3 秒一档 ×1.25，先还分辨率；码率不超过下次失败峰值的 80%；
//   * 主控端上报可视区（用户要像素）→ 分辨率降档立刻撤销；
//   * 每一步都留下 step/from/to/reason 供日志使用。
//   * 分辨率地板（2026-12-04 NYCD-128 按实测重算）：1920 档≥2300、1280/1080/960≥1700、540≥850；到底停住并置
//     last_floor_hit()，会话层据此打 `adaptive floor=.. reason=resolution_floor`。
//
// 2026-12-03 现场改的口径（NYCD-125）："实测低于目标 85% 就降"这条判据本身是错的。
// 用户拖动时桌面上只有一个光标在动，编码器本来就不需要发满 8000 kbps，宿主实测 232 kbps、
// 客户端零丢包、发送队列空 —— 旧判据把这种样本当成"链路只剩 232 kbps"，目标 8000 直落
// 1200，画面糊成一团；升档又要求"实测 > 目标×1.15"，而被封在 1200 的编码器永远发不出
// 1380，于是降下去就再也上不来。现在两个方向都只看**拥塞证据**（序号跳空 / 队列积压 /
// 本端丢帧）。原来那两条用例（`..._low_sample_degrades_bitrate_first`、
// `..._floor_stops_degrade_and_is_reported`）的断言没删，改成了"喂同样的低实测、同时给
// 拥塞证据"的形状 —— 少的是"低实测本身算数"这个前提，不是覆盖。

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

/**
 * 一次反馈：按 kbps 与 1 秒区间造字节数。
 *
 * `evidence` = 本窗口的拥塞证据条数（feedback_gate 的结论），0 = 链路没出问题。
 * 这是"降不降"的唯一判据（2026-12-03），所以凡是期望降档的用例都必须给非 0。
 */
bool Feed(AdaptiveRateController* controller, std::uint32_t kbps, std::uint64_t now_ms,
          std::uint32_t evidence = 0) {
  const std::uint64_t bytes = static_cast<std::uint64_t>(kbps) * 1000ull / 8ull;
  return controller->OnFeedback(bytes, 1000, 30, evidence, 0, now_ms);
}

/**
 * 一直喂"没带宽 + 有积压证据"的样本，直到分辨率降到目标档。
 *
 * 为什么要循环而不是数拍子：加了分辨率地板之后，每次降分辨率都会重新打开一段码率余量
 * （1280 宽的地板是 700，比 1920 宽的 1200 低），所以"降码率"这一步会在地板下移后再走一次。
 * 这是有意的行为（先省码率、再省分辨率），用例只关心**最终的档位与顺序**，不该钉死拍数。
 */
bool DegradeUntilWidth(AdaptiveRateController* controller, std::uint32_t width, std::uint64_t* t) {
  for (int guard = 0; guard < 40 && controller->target().width != width; ++guard) {
    *t += 500;
    (void)Feed(controller, 100, *t, 3);
  }
  return controller->target().width == width;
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

TEST(adaptive_rate_low_sample_alone_does_not_degrade) {
  // 2026-12-03 现场的形状：桌面上只有一个光标在动，编码器 1 秒只产出 232 kbps。
  // 客户端零丢包、发送队列空 —— 链路好得很，这不是拥塞。旧判据在这里直接把目标按到地板。
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  std::uint64_t t = 0;
  for (int index = 0; index < 8; ++index) {
    t += 1000;
    CHECK(!Feed(&controller, 232, t, /*evidence=*/0));
  }
  CHECK_EQ(controller.measured_kbps(), 232u);
  CHECK_EQ(controller.target().kbps, 8000u);
  CHECK_EQ(controller.target().fps, 30u);
  CHECK_EQ(controller.target().width, 1920u);
  CHECK(controller.last_step() == AdaptiveStepKind::None);
  CHECK(!controller.last_floor_hit());

  // 同一份低实测、但客户端报了序号跳空（3 条）→ 真的在丢，这时才降，且夹到 1080p 地板。
  CHECK(Feed(&controller, 232, t + 1000, /*evidence=*/3));
  CHECK_EQ(controller.target().kbps, 2300u);
  CHECK(controller.last_floor_hit());
  CHECK_EQ(controller.target().fps, 30u);
  CHECK_EQ(controller.target().width, 1920u);
  CHECK(controller.last_step() == AdaptiveStepKind::Bitrate);
  CHECK_EQ(controller.last_from(), 8000u);
  CHECK_EQ(controller.last_to(), 2300u);
  CHECK(std::string(controller.last_reason()) == "loss");
}

TEST(adaptive_rate_bitrate_lands_on_eighty_percent_of_measured) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 实测 4000 kbps + 有积压证据：目标 = 3200（实测的 80%，留 20% 余量给它涨回去）。
  // 为什么把实测改成 4000 而不是原来的 2000：2000 的 80% 是 1600，已经低于 1920 档地板
  // 2300（NYCD-128 实测重算），那一档会被地板夹住，用例就测不到 80% 这条公式了。
  CHECK(controller.OnFeedback(500000, 1000, 30, 2, 0, 0));
  CHECK_EQ(controller.target().kbps, 3200u);
}

TEST(adaptive_rate_degrades_fps_then_resolution) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  std::uint64_t t = 0;
  // 连续低实测 + 有积压证据：先把码率打到 1920 宽的地板（2300）。
  Feed(&controller, 100, t, 3);
  CHECK_EQ(controller.target().kbps, 2300u);
  CHECK_EQ(controller.target().fps, 30u);
  // 同样的低实测，但**没有**积压证据：一个数都不许动（内容便宜 ≠ 拥塞）。
  CHECK(!Feed(&controller, 100, t + 1000, 0));
  CHECK_EQ(controller.target().fps, 30u);
  // 有积压证据 → 帧率 30 → 15。
  CHECK(Feed(&controller, 100, t + 1500, 3));
  CHECK_EQ(controller.target().fps, 15u);
  CHECK(controller.last_step() == AdaptiveStepKind::Fps);
  CHECK_EQ(controller.target().width, 1920u);
  // 再不够 → 15 → 10。
  CHECK(Feed(&controller, 100, t + 2000, 3));
  CHECK_EQ(controller.target().fps, 10u);
  // 帧率到底 → 分辨率 1920 → 1280（这一步之间可能先再降一次码率到 720p 地板，见
  // DegradeUntilWidth 的注释）。
  t = 2000;
  CHECK(DegradeUntilWidth(&controller, 1280u, &t));
  CHECK_EQ(controller.target().fps, 10u);
  // 再降 → 960。
  CHECK(DegradeUntilWidth(&controller, 960u, &t));
  CHECK_EQ(controller.bitrate_floor_kbps(), 1700u);
  // 960 宽与 1080 可视区同档，地板是 1700（NYCD-128 实测）：再走码率就该停在 1700，
  // （再降就是没画面）。
  for (int guard = 0; guard < 5; ++guard) {
    t += 500;
    (void)Feed(&controller, 100, t, 3);
  }
  CHECK_EQ(controller.target().kbps, 1700u);
  CHECK_EQ(controller.target().width, 960u);
  CHECK(!Feed(&controller, 100, t + 1000, 3));
  CHECK_EQ(controller.target().kbps, 1700u);
  CHECK(controller.last_floor_hit());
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
  CHECK(!controller.OnFeedback(5000ull, 1000, 1, 3, 0, 0));
  CHECK_EQ(controller.target().kbps, 8000u);
  // 第三个样本才是真判据（夹到 1920 宽的地板 2300）。
  CHECK(controller.OnFeedback(5000ull, 1000, 1, 3, 0, 3000));
  CHECK_EQ(controller.target().kbps, 2300u);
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
  std::uint64_t t = 0;
  CHECK(DegradeUntilWidth(&controller, 960u, &t));
  CHECK_EQ(controller.target().fps, 10u);
  // 链路恢复（这一秒没有拥塞证据）。3 秒观察窗内一次都不许动。
  CHECK(!Feed(&controller, 5000, t + 1000));   // 距上次变化 1.0s
  CHECK(!Feed(&controller, 5000, t + 2500));   // 2.5s：仍然不许动
  CHECK_EQ(controller.target().width, 960u);
  // 满 3 秒后：先还分辨率，而不是先涨码率。
  CHECK(Feed(&controller, 5000, t + 3500));
  CHECK_EQ(controller.target().width, 1280u);
  CHECK(controller.last_step() == AdaptiveStepKind::Resolution);
}

TEST(adaptive_rate_recovers_without_overshoot) {
  // 2026-12-03 现场的另半边："变清楚要等很久"。旧判据要求实测 > 目标×1.15 才升档，
  // 而编码器被目标码率封住之后实测永远到不了那个数 —— 降下去就再也升不回来。
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  std::uint64_t t = 0;
  // 真的被拥塞打到地板（有证据），并一路降到底：960 宽 + 10fps + 1700 kbps。
  CHECK(DegradeUntilWidth(&controller, 960u, &t));
  t += 500;
  // 已经压在地板上、帧率也到底了：这一拍一个数都不该动（再降就是没画面）。
  CHECK(!Feed(&controller, 50, t, 4));
  CHECK_EQ(controller.target().kbps, 1700u);
  CHECK_EQ(controller.target().fps, 10u);
  CHECK_EQ(controller.target().width, 960u);
  // 链路恢复：每秒一个**没有**超发余量的样本（实测正好等于目标），旧判据在这里永不升档。
  // 顺序必须是 分辨率 → 帧率 → 码率。
  t += 3000;
  CHECK(Feed(&controller, controller.target().kbps, t));
  CHECK_EQ(controller.target().width, 1280u);
  t += 3000;
  CHECK(Feed(&controller, controller.target().kbps, t));
  CHECK_EQ(controller.target().width, 1920u);
  t += 3000;
  CHECK(Feed(&controller, controller.target().kbps, t));
  CHECK_EQ(controller.target().fps, 15u);
  t += 3000;
  CHECK(Feed(&controller, controller.target().kbps, t));
  CHECK_EQ(controller.target().fps, 30u);
  // 码率只许一档一档地涨（×1.25），但必须**能涨**：旧实现的上限是"上次失败峰值×80%"，
  // 而峰值在每个降档点都被覆盖成当前值，于是这里一步都涨不动。
  const std::uint32_t from_floor = controller.target().kbps;
  for (int step = 0; step < 5; ++step) {
    t += 3000;
    CHECK(Feed(&controller, controller.target().kbps, t));
  }
  CHECK(controller.target().kbps > from_floor);
  // 必须真的涨过地板（1700）：只起步但涨不动不算恢复。
  CHECK(controller.target().kbps > 1700u);
}

TEST(adaptive_rate_bitrate_upgrade_caps_at_eighty_percent_of_peak) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 8000 → 实测 4000 且有积压时降到 3200（峰值记 8000）。实测 2000 的 80% 会被 1920 档
  // 地板 2300 夹住，测不到这条上限公式。
  Feed(&controller, 4000, 0, 3);
  CHECK_EQ(controller.target().kbps, 3200u);
  // 长时间没有拥塞证据：升档一次 +25%，但绝不允许一次跳回 8000。
  std::uint64_t t = 3000;
  for (int index = 0; index < 6; ++index) {
    Feed(&controller, 8000, t);
    t += 3000;
  }
  CHECK(controller.target().kbps > 3200u);
  CHECK(controller.target().kbps <= 6400u);   // 8000 * 0.8
}

TEST(adaptive_rate_peak_does_not_follow_the_descent) {
  // 一路降下来时，"上次失败峰值"如果每降一步就被覆盖，升档上限（峰值×80%）会跟着当前
  // 目标一起往下走 —— 降得越多，理论上限越低，恢复就越没指望（2026-12-03 现场）。
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  std::uint64_t t = 0;
  // 8000 → 实测 1600 的 80% = 1280，低于 1920 档地板 2300 → 一步就夹到 2300。
  CHECK(Feed(&controller, 1600, t, 3));
  CHECK_EQ(controller.target().kbps, 2300u);
  t += 1000;
  CHECK(Feed(&controller, 900, t, 3));
  CHECK_EQ(controller.target().kbps, 2300u);   // 夹到地板，不跟着实测继续掉
  // 链路恢复：满 3 秒后必须能升回去，先还帧率（升档顺序 分辨率→帧率→码率）。
  t += 3000;
  CHECK(Feed(&controller, 1200, t));
  CHECK_EQ(controller.target().fps, 30u);
  CHECK_EQ(controller.target().kbps, 2300u);   // 这一步还没轮到我码率
  for (int index = 0; index < 6; ++index) {
    t += 3000;
    // 涨到峰值上限之后就涨不动了（那是有意的），所以这里只喂不逐拍断言。
    (void)Feed(&controller, controller.target().kbps, t);
  }
  // 码率真的涨起来了，且上限来自**第一次**失败（8000×80%=6400），不是地板。
  CHECK(controller.target().kbps > 2300u);
  CHECK(controller.target().kbps <= 6400u);
}

TEST(adaptive_rate_loss_reason_is_distinguishable) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  CHECK(controller.OnFeedback(1000, 1000, 30, 3, 40, 0));
  // 有拥塞证据时 reason=loss（事后要能分开"链路挤"与"内容便宜"）。
  CHECK(std::string(controller.last_reason()) == "loss");
  // 对照：同样的实测、没有证据 → 没有任何 step。
  AdaptiveRateController quiet(DefaultLimits());
  Warm(&quiet);
  CHECK(!quiet.OnFeedback(1000, 1000, 30, 0, 40, 0));
  CHECK(std::string(quiet.last_reason()) == "none");
}

// ---- 分辨率地板（2026-11-30 P0）----
//
// 现场：静止桌面 + 手机面板 `1080p · 4.3fps · 目标码率 200 kbps`。200 kbps 的 1080p
// 不是"能用"，是"糊成一片"。地板在这里钉住三个档位，并且必须能被日志解释。

TEST(adaptive_rate_floor_values_by_resolution) {
  using nycdesk::media::ResolutionBitrateFloor;
  // 三档，分界落在真实分辨率阶梯上（NYCD-128 按实测重算，依据见 adaptive_rate.cpp）。
  CHECK_EQ(ResolutionBitrateFloor(1920), 2300u);   // 1920 档
  CHECK_EQ(ResolutionBitrateFloor(2560), 2300u);   // 比源还宽也按最高档
  CHECK_EQ(ResolutionBitrateFloor(1600), 2300u);   // 分界：1600 起算最高档
  CHECK_EQ(ResolutionBitrateFloor(1599), 1700u);   // 1280 档
  CHECK_EQ(ResolutionBitrateFloor(1280), 1700u);
  CHECK_EQ(ResolutionBitrateFloor(1080), 1700u);   // 手机竖屏最常用的可视区宽度
  CHECK_EQ(ResolutionBitrateFloor(1100), 1700u);
  CHECK_EQ(ResolutionBitrateFloor(1099), 1700u);   // 旧表在这里掉到 400 —— 现场那条
  CHECK_EQ(ResolutionBitrateFloor(960), 1700u);    // 分界：900 起算中档
  CHECK_EQ(ResolutionBitrateFloor(900), 1700u);
  CHECK_EQ(ResolutionBitrateFloor(899), 850u);     // 540 档
  CHECK_EQ(ResolutionBitrateFloor(640), 850u);
  // 宽度未知按最高档：猜成 540p 就是现场那条"1080p 被压到 400 kbps"。
  CHECK_EQ(ResolutionBitrateFloor(0), 2300u);
}

TEST(adaptive_rate_source_width_arrives_after_construction) {
  // 会话层建控制器时几何还没取到（source_width=0）：档位表为空，降分辨率空转。
  // 第一帧到手后 SetSourceWidth 补上，档位与地板都要跟着对齐。
  AdaptiveLimits limits = DefaultLimits();
  limits.source_width = 0;
  AdaptiveRateController controller(limits);
  Warm(&controller);
  CHECK_EQ(controller.bitrate_floor_kbps(), 2300u);   // 未知宽度 -> 最高档
  controller.SetSourceWidth(1280);
  CHECK_EQ(controller.bitrate_floor_kbps(), 1700u);   // 1280 档
  // 现在档位表有了：有积压证据且码率到了地板，分辨率能降。
  std::uint64_t t = 0;
  for (int guard = 0; guard < 6; ++guard) {
    t += 1000;
    (void)Feed(&controller, 50, t, 3);
  }
  CHECK_EQ(controller.target().width, 960u);
  // 960 与 1080 可视区同档：地板不随这一步下移（1700）—— 这正是新表刻意的合并。
  CHECK_EQ(controller.bitrate_floor_kbps(), 1700u);
}

TEST(adaptive_rate_floor_caps_bitrate_under_backlog) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  CHECK_EQ(controller.bitrate_floor_kbps(), 2300u);
  std::uint64_t t = 0;
  // 一路喂"几乎没有带宽 + 有积压"的样本：码率不许低于地板。帧率会降（那是有意的：
  // 有积压时先拿时间分辨率换），但 1920 这一档一帧都不许被糊到地板以下。
  for (int index = 0; index < 4; ++index) {
    t += 1000;
    (void)Feed(&controller, 50, t, 3);
    CHECK(controller.target().kbps >= 2300u);
  }
  CHECK_EQ(controller.target().fps, 10u);
  CHECK(controller.last_floor_hit());
}

TEST(adaptive_rate_floor_follows_resolution_steps) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  std::uint64_t t = 0;
  // 有积压 → 帧率先降到底，再降分辨率到 1280：码率地板随之从 2300 变成 1700。
  t = 0;
  CHECK(DegradeUntilWidth(&controller, 1280u, &t));
  CHECK_EQ(controller.bitrate_floor_kbps(), 1700u);
  // 地板跟着分辨率下移之后，降码率这一步会重新走一次，正好停在 1280 档的地板上。
  t += 1000;
  CHECK(Feed(&controller, 50, t, 3));
  CHECK_EQ(controller.target().kbps, 1700u);
  CHECK_EQ(controller.target().width, 1280u);
  // 再多一拍证据：码率已经压在地板上，不许再掉；这一拍动的是分辨率（1280 → 960）。
  t += 1000;
  CHECK(Feed(&controller, 50, t, 3));
  // 960 与 1280 同档地板（1700）：这一步动的是分辨率，码率停在板上不动。
  CHECK_EQ(controller.target().kbps, 1700u);
  CHECK_EQ(controller.target().width, 960u);
  CHECK(controller.last_floor_hit());
}

TEST(adaptive_rate_floor_never_exceeds_configured_bitrate) {
  // 控制器这一层的地板永远夹在 max_kbps 之下（"地板变上限"是另一种病）。
  // 注意 2026-12-01 之后 CLI 的 --bitrate 300 到不了这里：`EnforceBitrateFloor` 在
  // 启动阶段就把它抬到了该分辨率档位的地板（见下面的用例）。这条守的是**直接构造
  // 控制器**的调用方，不是用户能表达出来的组合。
  AdaptiveLimits limits = DefaultLimits();
  limits.max_kbps = 300;
  AdaptiveRateController controller(limits);
  Warm(&controller);
  CHECK_EQ(controller.target().kbps, 300u);
  CHECK_EQ(controller.bitrate_floor_kbps(), 300u);
  // 没有证据：什么都不动。
  CHECK(!Feed(&controller, 50, 1000));
  CHECK_EQ(controller.target().kbps, 300u);
  // 有证据：帧率可以让（那是时间分辨率），但码率一步都不许离开 300 —— 地板 = 上限。
  CHECK(Feed(&controller, 50, 2000, 3));
  CHECK_EQ(controller.target().kbps, 300u);
  CHECK_EQ(controller.target().fps, 15u);
}

// ---- 可视区上报 = 用户要像素（2026-12-03，NYCD-125）----
//
// 现场：拖完手松手要看清细节时，编码器还停在降档后的 960 宽 —— 用户刚要到的那点清晰度
// 又被替她拿走了。可视区大小一次会话里几乎不变，SetMaxWidth 的"变了才重建"不会触发，
// 所以必须有一个显式的"撤销分辨率降档"。

TEST(adaptive_rate_viewport_restores_resolution) {
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  // 先按主控端可视区把上限收到 1080（手机竖屏），再被拥塞降到 960。
  controller.SetMaxWidth(1080);
  CHECK_EQ(controller.target().width, 1080u);
  std::uint64_t t = 0;
  CHECK(DegradeUntilWidth(&controller, 960u, &t));
  CHECK_EQ(controller.target().width, 960u);
  // 用户上报可视区：立刻回到上限档，并留下一条可解释的 step（reason=viewport）。
  CHECK(controller.RestoreResolution(t + 100));
  CHECK_EQ(controller.target().width, 1080u);
  CHECK(controller.last_step() == AdaptiveStepKind::Resolution);
  CHECK(std::string(controller.last_reason()) == "viewport");
  CHECK_EQ(controller.last_from(), 960u);
  CHECK_EQ(controller.last_to(), 1080u);
  // 再报一次：已经在最高档 → 空操作（不然每次上报都会白请求一颗 IDR）。
  CHECK(!controller.RestoreResolution(t + 200));
}

TEST(adaptive_rate_viewport_never_exceeds_the_new_cap) {
  // 撤销降档不能把宽度还回到"比用户的可视区还大"的档上去。
  AdaptiveRateController controller(DefaultLimits());
  Warm(&controller);
  controller.SetMaxWidth(1280);
  std::uint64_t t = 0;
  CHECK(DegradeUntilWidth(&controller, 960u, &t));
  // 用户把窗口变小了：上限变成 1080 时档位表重建、目标回到 1080；此时再撤销也只是同一档。
  controller.SetMaxWidth(1080);
  CHECK_EQ(controller.target().width, 1080u);
  (void)controller.RestoreResolution(t + 100);
  CHECK_EQ(controller.target().width, 1080u);
}

// ---- 启动期的地板兜底（2026-12-01）----
//
// 同一张地板表还有第二个入口：脚本、旧配置文件、手改参数直接启动宿主时，
// `--bitrate 300` 绕过了设置页与 desktop_settings 的约束。这里是最后一道闸，
// 纠正方向固定为保分辨率、抬码率，并让日志留下 reason=below_floor。

TEST(adaptive_rate_enforce_floor_on_startup) {
  using nycdesk::media::BitrateFloorDecision;
  using nycdesk::media::EnforceBitrateFloor;
  // 用户现场那一组：不缩放（宽度未知 → 按最高档）+ 300 kbps。
  const BitrateFloorDecision unscaled = EnforceBitrateFloor(0, 300);
  CHECK(unscaled.corrected);
  CHECK_EQ(unscaled.requested_kbps, 300u);
  CHECK_EQ(unscaled.effective_kbps, 2300u);
  // 显式 --max-width 1280：地板是 1700，别拿最高档的数去抬它。
  const BitrateFloorDecision wide = EnforceBitrateFloor(1280, 300);
  CHECK(wide.corrected);
  CHECK_EQ(wide.effective_kbps, 1700u);
  // 手机竖屏最常用的可视区宽度（1080）：这一档正是旧表判成 540 档、按到 400 的那一档。
  const BitrateFloorDecision viewport = EnforceBitrateFloor(1080, 300);
  CHECK(viewport.corrected);
  CHECK_EQ(viewport.effective_kbps, 1700u);
  // 合法值一个字都不许动：兜底只处理"低于地板"。
  const BitrateFloorDecision legal = EnforceBitrateFloor(1920, 4000);
  CHECK(!legal.corrected);
  CHECK_EQ(legal.effective_kbps, 4000u);
  const BitrateFloorDecision legal720 = EnforceBitrateFloor(1280, 2000);
  CHECK(!legal720.corrected);
  CHECK_EQ(legal720.effective_kbps, 2000u);
  // 0 = 不限（CLI 没给值时另有默认 8000）：不许被抬成一个具体上限。
  const BitrateFloorDecision unlimited = EnforceBitrateFloor(0, 0);
  CHECK(!unlimited.corrected);
  CHECK_EQ(unlimited.effective_kbps, 0u);
}

// ---- 关键帧间距策略（2026-12-01，Captain 定三档）----
//
// "一颗 IDR 值多少秒预算"是码率的函数：1080p 一颗关键帧 60–120 KB，在 300 kbps 下就是
// 1.6–3.2 秒的预算。这三档不是美学选择，是算出来的。

TEST(adaptive_rate_keyframe_interval_by_bitrate) {
  using nycdesk::media::KeyframeIntervalForKbps;
  CHECK_EQ(KeyframeIntervalForKbps(8000), 60u);
  CHECK_EQ(KeyframeIntervalForKbps(2000), 60u);
  CHECK_EQ(KeyframeIntervalForKbps(1500), 60u);   // 分界
  CHECK_EQ(KeyframeIntervalForKbps(1499), 40u);
  CHECK_EQ(KeyframeIntervalForKbps(800), 40u);    // 分界
  CHECK_EQ(KeyframeIntervalForKbps(799), 25u);
  CHECK_EQ(KeyframeIntervalForKbps(300), 25u);
}
