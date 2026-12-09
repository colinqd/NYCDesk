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

// ---- 码率地板（NYCD-128 按实测重算，数值不是调出来的）----
//
// 依据：1080×608@30 一屏密集桌面（62 行 13px 文字 + 标题栏/菜单栏/边框/滚动条 + 12px 等宽
// 代码区）用产品编码器/解码器回环，三条指标（文字行 Y-PSNR / 墨迹 IoU / Windows OCR 字符
// 错误率）与源图自身对照，判据是「iou_body ≥ 0.90 且 cer_body ≤ 源图 + 0.05」：
//
//   实发 kbps   400    700   1000   1400   1800+
//   iou_body   0.784  0.850  0.885  0.915  0.928
//   cer_body   0.436  0.289  0.195  0.121  0.115   （源图自身 0.111）
//
// 也就是说 1080 宽上文字可读需要**实发** ≈1900 kbps；而硬上限是目标的 1.15 倍
// （BitrateBudget），所以目标地板 = 1900 / 1.15 ≈ 1650，取整到 1700。
// 其余档按同一方法在各真实阶梯（1920 / 1280 / 960 / 540）上量，并取整到 50 的倍数：
//   1920 档实发 2600 可读 → 2600/1.15 ≈ 2261 → 2300
//   1280 档实发 1700 可读 → ≈1478 → 1500，但同一张表里 1080 的可视区落在这一档，
//                        取两者较大者 → 1700（表必须单调不增，不能"越宽的档地板越低"）
//   960 与 1080 同档（1080 是最常见的可视区宽度）→ 1700
//   540 档实发 950 可读 → 826 → 850
//
// 三档，分界落在**真实阶梯**上（1600 = 1920 档之下、900 = 1280/960 档之下），不再是
// 旧表的 1600/1100 —— 那两条分界把最常见的 1080 判进了 540 档（400 kbps，0.02 bpp）。
constexpr std::uint32_t kFloorWideWidth = 1600;    // ≥ 1600：1920 档及其以上
constexpr std::uint32_t kFloorMidWidth = 900;      // ≥ 900：1280 / 1080 可视区 / 960
constexpr std::uint32_t kFloorWideKbps = 2300;
constexpr std::uint32_t kFloorMidKbps = 1700;
constexpr std::uint32_t kFloorNarrowKbps = 850;

// ---- 升档（NYCD-132，Captain 2026-12-04 拍板）----
//
// 旧策略是「每 3 秒 +25%」：从地板 1700 爬到 6400 要 5 档 + 3 个还原档，
// 实测放开链路后要 **39 秒** 才回到清晰 —— 而这正是用户原话「缩放变清楚的延迟会高」
// 的现代版（reports/NYCD-129.md §6）。
//
// 新的判据把「慢」从"等时间"换成"等证据"，两个方向都不再数秒：
//   * 连续 kHeadroomSamples 个样本都没有拥塞证据 → 一次升档事件；
//   * 一次升档事件 = **每一维各上一档**（分辨率、帧率各上一档，码率 ×2），
//     受 peer_peak×80% 与档位上限约束。维度内的顺序与旧 Improve 相同（分辨率 → 帧率 →
//     码率），但它们本来就是同一次 Configure 里一起生效的东西：拆成三拍只是把"一次变清楚"
//     拆成三次请求 IDR，用户看到的还是一段一段地变。
//
// 降档仍然是**一次一档、按写死的顺序**（见 Degrade）：拥塞证据只说明"这个目标太高"，
// 说不清能装多少，所以往下降要保守；往上升则是"链路刚刚证明它装得下"，可以迈大步。
//
// kImproveHoldMs 不是"观察窗"，是**反馈频率的保险**：判据按样本数计，而样本率由对端决定
// （今天的客户端 1 秒一个；一个 100 ms 一报的对端会把"2 个样本"变成 200 ms 一次的电梯，
// 把上行速率推成方波）。1 秒只是"别比人的感知还快"，不是"慢升"的残留。
constexpr std::uint64_t kImproveHoldMs = 1000;
/** 判「链路有余量」要几个连续样本。 */
constexpr std::uint32_t kHeadroomSamples = 2;
/**
 * 「连续」按时间算：两个样本之间超过这么久就不是连续了，streak 归零。
 *
 * 为什么不能只数次数：被 feedback_gate 忽略的样本（静止态、本窗口没发帧）根本到不了这里，
 * 一条 30 秒的静止期之后来的第一个样本如果接着之前的 streak 计数，就等于把两个不相干的
 * 时刻当成"连续两次证明"。5 秒是给"今天的对端 1 秒一报"留的 5 倍余量：更慢的对端
 * （或者一次调度抖动）不该因为这条被判成"没有证据"。
 */
constexpr std::uint64_t kHeadroomGapMs = 5000;
/**
 * 升档的稳定期（毫秒）：最近这段时间里没有拥塞证据，才允许造价一档。
 *
 * 取 5 秒而不是 10 秒：NYCD-132 的验收条是「从地板回到 6400 kbps ≤ 10 秒」，
 * 5 秒稳定期 + 两拍证据 + 1 秒间隔，实测仍在 10 秒内（reports/NYCD-200.md §修后指标）。
 */
constexpr std::uint64_t kImproveStableMs = 5000;
/** 预热样本数：头 2 个反馈周期只记账不下判断（理由见 OnFeedback 里的注释）。 */
constexpr std::uint32_t kMinSamplesBeforeJudge = 2;
/** 升档上限：目标不超过上次失败峰值的 80%。 */
constexpr std::uint32_t kPeakCapPercent = 80;
}  // namespace

std::uint32_t ResolutionBitrateFloor(std::uint32_t target_width) noexcept {
  // 宽度未知（0）按最高档算。判据是"猜错哪边代价大"：猜成 1080p 只会在小屏会话里多留
  // 一点码率（还有 max_kbps 夹着）；猜成 540p 就是用户现场看到的"1080p 被压到 400 kbps，
  // 糊成一团"。宽高一旦可知，会话层会用 SetSourceWidth 把它换成真实档位。
  if (target_width == 0) return kFloorWideKbps;
  if (target_width >= kFloorWideWidth) return kFloorWideKbps;   // 1920 档
  if (target_width >= kFloorMidWidth) return kFloorMidKbps;     // 1280 / 1080 可视区 / 960
  return kFloorNarrowKbps;                                      // 540 档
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
  // 可视区只改**上限**，不改当前档位（2026-12-09 NYCD-200：两套策略各拉一次，实测
  // 一分钟内 1920↔1280↔960↔1920 翻了一百多次）。这里只把当前档位夹进新档位表 ——
  // 上限变大时画面变宽是"上限变了"，不是"升了一档"；真正的升档只走 Improve 那一条。
  if (resolution_level_ >= width_count_) {
    resolution_level_ = width_count_ - 1;
  }
  target_.width = widths_[resolution_level_];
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
  // 升档只认「链路已经证明装得下」：连续 kHeadroomSamples 个样本有余量。
  // 不是"等 3 秒"——用户投诉的就是它（39 秒才变清楚，见文件头 kImproveHoldMs 那段）。
  if (headroom_streak_ < kHeadroomSamples) {
    return false;
  }
  if (now_ms - last_change_ms_ < kImproveHoldMs) {
    return false;
  }
  // 稳定期冷却（2026-12-09 NYCD-200，Captain 拍板）：最近 kImproveStableMs 内出现过拥塞
  // 证据就不许升。旧实现只有「2 个连续余量样本 + 1 秒间隔」，于是"丢一包→降一档→下两拍
  // 又升回去"可以一直循环（现场 4 秒内 1920→1280→960→1920）。损失信号只降不抬：
  // 抬档必须踩在一段**没有损失**的时间上。
  if (had_congestion_ && now_ms - last_congestion_ms_ < kImproveStableMs) {
    return false;
  }
  // 这次变化消费掉这段证据：下一次升档必须重新证一遍"链路装得下"，
  // 否则一个长窗口会把目标一路推上去，而中间谁也没再看链路一眼。
  headroom_streak_ = 0;
  const std::uint32_t from_width = target_.width;
  const std::uint32_t from_fps = target_.fps;
  const std::uint32_t from_kbps = target_.kbps;
  // 每一维各上一档，顺序与旧实现相同（分辨率 → 帧率 → 码率）。
  if (resolution_level_ > 0) {
    --resolution_level_;
    target_.width = widths_[resolution_level_];
  }
  if (fps_level_ > 0) {
    --fps_level_;
    target_.fps = kFpsLadder[fps_level_];
  }
  if (target_.kbps < limits_.max_kbps) {
    // ×2：有余量就成倍往上跳。上限一是档位上限（--bitrate），二是上次失败峰值的 80%——
    // 后者是唯一"被链路打过回票"的证据，跳过去只会在同一个地方再失败一次。
    std::uint32_t next = target_.kbps > limits_.max_kbps / 2 ? limits_.max_kbps : target_.kbps * 2;
    if (peer_peak_kbps_ > 0) {
      const std::uint32_t cap = peer_peak_kbps_ * kPeakCapPercent / 100u;
      if (next > cap) {
        next = cap;
      }
    }
    if (next > target_.kbps) {
      target_.kbps = next;
    }
  }
  if (target_.width == from_width && target_.fps == from_fps && target_.kbps == from_kbps) {
    return false;   // 三维都到头了：不报价、不请求 IDR
  }
  // 报哪一维：用户最先感知的是清晰度，所以宽度动了就以它命名；其次帧率；最后码率。
  // 一次升档可能三维同时动（见文件头），日志里的 target_* 三个数才是"动到了哪"的全貌。
  if (target_.width != from_width) {
    NoteChange(AdaptiveStepKind::Resolution, from_width, target_.width, "recover", now_ms);
  } else if (target_.fps != from_fps) {
    NoteChange(AdaptiveStepKind::Fps, from_fps, target_.fps, "recover", now_ms);
  } else {
    NoteChange(AdaptiveStepKind::Bitrate, from_kbps, target_.kbps, "recover", now_ms);
  }
  return true;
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
  // 两个方向都看同一个量：这一秒有没有拥塞证据。有就降（一次一档），没有就按"连续几个
  // 样本有余量"升（见 Improve）。改前是"实测低于目标 85% 降 / 高于 115% 升"，两头都错
  // （头注释第 2 条）。
  if (congestion_evidence > 0) {
    headroom_streak_ = 0;
    last_congestion_ms_ = now_ms;
    had_congestion_ = true;
    // reason 一律记 "loss"：它覆盖三种证据（序号跳空 / 队列积压 / 本端丢帧），
    // 哪一种在会话层那一行 `adaptive sample_ignored` 里分得清。
    return Degrade(now_ms, "loss");
  }
  // 这个样本能算「链路还有余量」的证据，前提是它没被拥塞打过回票。
  //
  // **不再要求「实收 ≥ 目标×90%」**（2026-12-04 实测推翻）：内容便宜时编码器本来就发不满
  // 目标，实测低不是"链路窄"的证据 —— feedback_gate.hpp 头注释 2026-12-03 那段已经为
  // 降档方向记过同一条教训，升档方向同样成立。代价是它曾经把恢复拖长：
  // 放开限速后目标 1700、逐秒实收 1206–1675（70–98%，一个 10fps 的 VBR 编码器就这样），
  // 90% 这条线让「连续 2 个样本」迟迟凑不齐，实测升档从 ~2 秒拖到 **14 秒**
  // （reports/NYCD-132.md §2 时刻表）。真正的余量证据是 feedback_gate 的 loss/backlog：
  // 它证明"我们发的都到了、本端也没有排不出去的队"，这已经足够支撑一次 ×2 的试探。
  if (last_feedback_ms_ != 0 && now_ms > last_feedback_ms_ &&
      now_ms - last_feedback_ms_ > kHeadroomGapMs) {
    headroom_streak_ = 0;
  }
  last_feedback_ms_ = now_ms;
  // 连续计数不设上限：目标已经到顶时它照样涨，下一次降档会把它清零。
  if (headroom_streak_ < 0xFFFFFFFFu) {
    ++headroom_streak_;
  }
  return Improve(now_ms);
}

}  // namespace media
}  // namespace nycdesk
