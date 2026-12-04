#include "nycdesk/media/adaptive_rate.hpp"

namespace nycdesk {
namespace media {
namespace {

/** 帧率档位：必须先降到 15 再到 10。再低就不是"能用"，而是"看不出在动"。 */
constexpr std::uint16_t kFpsLadder[] = {30, 15, 10};
/** 分辨率档位（宽的绝对值）：1080p → 720p → 540p。 */
constexpr std::uint32_t kWidthLadder[] = {1920, 1280, 960};
constexpr std::uint32_t kFpsLevels = sizeof(kFpsLadder) / sizeof(kFpsLadder[0]);
constexpr std::uint32_t kWidthLevels = sizeof(kWidthLadder) / sizeof(kWidthLadder[0]);

/** 升档观察窗：连续 3 秒没有拥塞证据才动一次（Captain 定的下限）。 */
constexpr std::uint64_t kImproveHoldMs = 3000;
/** 升档幅度与上限：目标不超过上次失败峰值的 80%。 */
constexpr std::uint32_t kImproveStepPercent = 125;
/** 预热样本数：头 2 个反馈周期只记账不下判断（理由见 OnFeedback 里的注释）。 */
constexpr std::uint32_t kMinSamplesBeforeJudge = 2;
constexpr std::uint32_t kPeakCapPercent = 80;

}  // namespace

std::uint32_t ResolutionBitrateFloor(std::uint32_t target_width) noexcept {
  // 宽度未知（0）按最高档算。判据是"猜错哪边代价大"：猜成 1080p 只会在小屏会话里多留
  // 一点码率（还有 max_kbps 夹着）；猜成 540p 就是用户现场看到的"1080p 被压到 400 kbps，
  // 糊成一团"。宽高一旦可知，会话层会用 SetSourceWidth 把它换成真实档位。
  if (target_width == 0) return 1200;
  if (target_width >= 1600) return 1200;   // 1080p 档
  if (target_width >= 1100) return 700;    // 720p 档
  return 400;                              // 540p 及更小的 --max-width
}

BitrateFloorDecision EnforceBitrateFloor(std::uint32_t target_width,
                                         std::uint32_t requested_kbps) noexcept {
  BitrateFloorDecision decision;
  decision.requested_kbps = requested_kbps;
  decision.effective_kbps = requested_kbps;
  // 0 = 不限：CLI 没给 --bitrate 时另有默认（8000），把"不限"抬成一个具体上限是反义。
  if (requested_kbps == 0) {
    return decision;
  }
  const std::uint32_t floor = ResolutionBitrateFloor(target_width);
  if (requested_kbps >= floor) {
    return decision;
  }
  decision.effective_kbps = floor;
  decision.corrected = true;
  return decision;
}

std::uint32_t KeyframeIntervalForKbps(std::uint32_t kbps) noexcept {
  if (kbps >= 1500) {
    return 60;
  }
  if (kbps >= 800) {
    return 40;
  }
  return 25;
}

void AdaptiveRateController::SetSourceWidth(std::uint32_t width) noexcept {
  // 只在"不知道源宽度"时补一次：第一帧到达之前控制器没有档位表，降分辨率这一步是空转的
  // （会话层建控制器时几何还没取到）。补上之后档位表才与真实分辨率对齐。
  if (width == 0 || limits_.source_width == width) {
    return;
  }
  limits_.source_width = width;
  BuildResolutionLadder();
}

void AdaptiveRateController::SetMaxWidth(std::uint32_t width) noexcept {
  if (width == limits_.max_width) {
    return;
  }
  limits_.max_width = width;
  BuildResolutionLadder();
  // 目标回到最高档：新的上限就是"当前能给的最好画面"。不重置 resolution_level_ 的话，
  // 控制器会停在旧档位的下标上 —— 上限调高时下标对应的宽度已经变了，画面会比上限还小。
  resolution_level_ = 0;
  target_.width = widths_[0];
}

bool AdaptiveRateController::RestoreResolution(std::uint64_t now_ms) noexcept {
  if (resolution_level_ == 0) {
    return false;
  }
  const std::uint32_t from = target_.width;
  resolution_level_ = 0;
  target_.width = widths_[0];
  NoteChange(AdaptiveStepKind::Resolution, from, target_.width, "viewport", now_ms);
  return true;
}

AdaptiveRateController::AdaptiveRateController(const AdaptiveLimits& limits) : limits_(limits) {
  if (limits_.min_kbps == 0) {
    limits_.min_kbps = 200;
  }
  if (limits_.max_kbps < limits_.min_kbps) {
    limits_.max_kbps = limits_.min_kbps;
  }
  if (limits_.max_fps == 0) {
    limits_.max_fps = 30;
  }
  BuildResolutionLadder();
  target_.kbps = limits_.max_kbps;
  target_.fps = limits_.max_fps;
  target_.width = widths_[0];
}

std::uint32_t AdaptiveRateController::bitrate_floor_kbps() const noexcept {
  const std::uint32_t width = target_.width == 0 ? widths_[0] : target_.width;
  // 地板不许高于用户设的码率上限：用 --bitrate 300 起的会话里，"地板 400" 会把码率
  // 反向抬高，那就不是地板而是下限抬升了。
  const std::uint32_t raw = ResolutionBitrateFloor(width);
  const std::uint32_t floor = raw < limits_.max_kbps ? raw : limits_.max_kbps;
  // 地板与全局下限取大者：用户用 --max-width 640 起会话时，全局 min_kbps 可能比地板还低，
  // 那时以地板为准（模糊不是"能用"）；反过来 CLI 把 min_kbps 抬高时以它为准。
  return floor > limits_.min_kbps ? floor : limits_.min_kbps;
}

void AdaptiveRateController::BuildResolutionLadder() {
  // 起点：CLI 给的 --max-width（有就它，没有就是源宽度）。源宽度未知时不降分辨率——
  // 不知道源多大就"猜一个档位"等于凭空改变用户看到的画面。
  const std::uint32_t base = limits_.max_width > 0
                                 ? limits_.max_width
                                 : (limits_.source_width > 0 ? limits_.source_width : 0);
  if (base == 0) {
    widths_[0] = 0;
    width_count_ = 1;
    return;
  }
  width_count_ = 0;
  widths_[width_count_++] = base;
  for (std::uint32_t index = 0; index < kWidthLevels; ++index) {
    if (kWidthLadder[index] >= base) {
      continue;   // 不比起点更小：这一档在本次会话里没有意义
    }
    if (width_count_ < kWidthLevels) {
      widths_[width_count_++] = kWidthLadder[index];
    }
  }
}

void AdaptiveRateController::NoteChange(AdaptiveStepKind kind, std::uint32_t from, std::uint32_t to,
                                        const char* reason, std::uint64_t now_ms) {
  last_step_ = kind;
  last_from_ = from;
  last_to_ = to;
  last_reason_ = reason;
  last_change_ms_ = now_ms;
}

bool AdaptiveRateController::Degrade(std::uint64_t now_ms, const char* reason) {
  // **只有拥塞证据才降**（头注释第 2 条）：证据由 feedback_gate 汇总——客户端报的序号跳空、
  // 发送队列积压、本端因队列满丢掉的帧。实测码率低本身不算证据：内容便宜时编码器本来就
  // 不会发满目标码率，拿它降档就是"拖动一下就糊"。
  if (last_evidence_ == 0) {
    return false;
  }
  // 顺序是写死的：码率 → 帧率 → 分辨率。理由见头注释第 1 条。
  //
  // 三档都只在有证据时走：码率先降只是少花点，帧率/分辨率是拿用户看得见的东西换带宽，
  // 前者代价小所以排在前面。这也是 Captain 2026-11-30 那条口径的落地点：积压/丢帧比
  // 带宽更早暴露问题。
  // 地板按**当前分辨率**算（Captain 2026-11-30 现场：1080p 被降到 200 kbps，画面糊成一团）。
  // 到了地板就停在板上并记 last_floor_hit_，让会话层能打一行
  // `adaptive floor=<kbps> reason=resolution_floor` —— 不然日志里只有"不降了"，看不出为什么。
  const std::uint32_t floor_kbps = bitrate_floor_kbps();
  const std::uint32_t next_kbps = measured_kbps_ * 8u / 10u;
  if (next_kbps < target_.kbps && target_.kbps > floor_kbps) {
    const std::uint32_t clamped = next_kbps < floor_kbps ? floor_kbps : next_kbps;
    if (clamped < target_.kbps) {
      last_floor_hit_ = clamped == floor_kbps;
      // 峰值只记**最高**的那一次失败：写成"每次都覆盖"的话，一路降下来时它跟着降，
      // 于是升档上限（峰值×80%）永远等于当前目标 —— 降下去就再也升不回来（2026-12-03 现场）。
      if (target_.kbps > peer_peak_kbps_) {
        peer_peak_kbps_ = target_.kbps;
      }
      const std::uint32_t from = target_.kbps;
      target_.kbps = clamped;
      NoteChange(AdaptiveStepKind::Bitrate, from, target_.kbps, reason, now_ms);
      return true;
    }
  } else if (target_.kbps <= floor_kbps && next_kbps < target_.kbps) {
    // 已经在板上：这一次降档被地板挡住。记下来，会话层据此打日志（不打的话运维只能看到
    // "目标码率不动"，猜不出是链路好了还是被地板挡住了）。
    last_floor_hit_ = true;
  }
  if (fps_level_ + 1 < kFpsLevels) {
    const std::uint32_t from = target_.fps;
    ++fps_level_;
    target_.fps = kFpsLadder[fps_level_];
    NoteChange(AdaptiveStepKind::Fps, from, target_.fps, reason, now_ms);
    return true;
  }
  if (resolution_level_ + 1 < width_count_) {
    const std::uint32_t from = target_.width;
    ++resolution_level_;
    target_.width = widths_[resolution_level_];
    NoteChange(AdaptiveStepKind::Resolution, from, target_.width, reason, now_ms);
    return true;
  }
  return false;   // 已经在最低档：再降就是"没画面"，那不是自适应该做的事
}

bool AdaptiveRateController::Improve(std::uint64_t now_ms) {
  if (now_ms - last_change_ms_ < kImproveHoldMs) {
    return false;
  }
  // 升档顺序与降档相反：先把分辨率还回去（用户最先感知的是清晰度），再帧率，再码率。
  if (resolution_level_ > 0) {
    const std::uint32_t from = target_.width;
    --resolution_level_;
    target_.width = widths_[resolution_level_];
    NoteChange(AdaptiveStepKind::Resolution, from, target_.width, "recover", now_ms);
    return true;
  }
  if (fps_level_ > 0) {
    const std::uint32_t from = target_.fps;
    --fps_level_;
    target_.fps = kFpsLadder[fps_level_];
    NoteChange(AdaptiveStepKind::Fps, from, target_.fps, "recover", now_ms);
    return true;
  }
  if (target_.kbps < limits_.max_kbps) {
    std::uint32_t next = target_.kbps * kImproveStepPercent / 100u;
    if (next > limits_.max_kbps) {
      next = limits_.max_kbps;
    }
    if (peer_peak_kbps_ > 0) {
      const std::uint32_t cap = peer_peak_kbps_ * kPeakCapPercent / 100u;
      if (next > cap) {
        next = cap;
      }
    }
    if (next > target_.kbps) {
      const std::uint32_t from = target_.kbps;
      target_.kbps = next;
      NoteChange(AdaptiveStepKind::Bitrate, from, target_.kbps, "recover", now_ms);
      return true;
    }
  }
  return false;
}

bool AdaptiveRateController::OnFeedback(std::uint64_t recv_bytes, std::uint32_t interval_ms,
                                        std::uint32_t recv_frames,
                                        std::uint32_t congestion_evidence, std::uint16_t rtt_ms,
                                        std::uint64_t now_ms) {
  (void)rtt_ms;   // 暂时只进日志：RTT 的判据阈值要先有真机数据才敢定，不拍脑袋降档
  if (interval_ms == 0) {
    return false;   // 畸形样本：没有可测量的量
  }
  // 启动预热：会话刚建立的头两秒样本没有代表性（首个关键帧还没拼完、SRP/start 往返占掉
  // 大半区间），拿它当"链路出问题"会把码率一上来就按到地板。
  if (samples_ < kMinSamplesBeforeJudge) {
    ++samples_;
    return false;
  }
  if (recv_bytes == 0 && recv_frames == 0) {
    // 一整秒什么都没收到：这**不是**"链路只有 0 带宽"，而是"这一秒没有画面"（桌面静止、
    // 帧率已降到 10、或本端正好在解上一帧）。样本必须带信息才用。
    return false;
  }
  // kbps = 字节 × 8 / 毫秒 —— 注意**不是** ×1000：乘了 1000 的话 250 KB/s 会被算成
  // 200 万 kbps，自适应会认为链路宽得没边，永远不降档（这条单测先红过一次）。
  // 这个数只进日志与"降多少"的算式，**不再**用来判断"链路是不是变差了"。
  measured_kbps_ = static_cast<std::uint32_t>(recv_bytes * 8ull /
                                              static_cast<std::uint64_t>(interval_ms));
  last_evidence_ = congestion_evidence;
  // 两个方向都看同一个量：这一秒有没有拥塞证据。有就降（一次一档），没有就按 3 秒窗
  // 慢升。改前是"实测低于目标 85% 降 / 高于 115% 升"，两头都错（头注释第 2 条）。
  if (congestion_evidence > 0) {
    // reason 一律记 "loss"：它覆盖三种证据（序号跳空 / 队列积压 / 本端丢帧），
    // 哪一种在会话层那一行 `adaptive sample_ignored` 里分得清。
    return Degrade(now_ms, "loss");
  }
  return Improve(now_ms);
}

}  // namespace media
}  // namespace nycdesk
