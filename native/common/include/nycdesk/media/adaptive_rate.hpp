// 拥塞自适应（AIMD）：把接收端每秒上报的「实收」与本端自己的积压变成编码器的目标。
//
// 为什么需要它：2026-11-30 现场，被控端固定推 1545–2271 kbps，而家里 WiFi 只给约
// 24 KB/s（192 kbps）。多出来的字节不会消失，只会堆在发送队列与 TCP 缓冲里，表现为
// 「关键帧永远拼不齐 → 一直黑屏」和「画面延迟越拖越大」。降规格（--max-width）能治，
// 但那是人工的；这条是让被控端**自己**跟着链路走。
//
// 三条纪律（Captain 2026-11-30 定，第 2 条 2026-12-03 按现场改写）：
//   1. 降级顺序写死：码率 → 帧率(30→15→10) → 分辨率(1080→720→540)。顺序不能由数据
//      决定：先降码率只损失画质，先降分辨率会让文字先糊掉。
//   2. **降档只认拥塞证据，不认「实测低于目标」**：桌面内容便宜时（拖动时只有一个光标
//      在动、静止窗口）编码器本来就不会发满目标码率，拿"它没想发更多"当"链路塞不下"
//      会一路把画面按到地板。2026-12-03 现场就是这样：拖动 → 实测 232 kbps 而链路零
//      丢包、发送队列空 → 目标 8000 直接掉到 1200，画面糊成一团。
//      升档同样是「没有拥塞证据才升」；旧实现是 3 秒一档 ×1.25，实测放开链路后要 39 秒才
//      回到清晰（reports/NYCD-129.md §6）。2026-12-04（NYCD-132）改成「连续 2 个样本有余量
//      → 每一维各上一档、码率 ×2」，判据与理由见 adaptive_rate.cpp 的 kImproveHoldMs 段。
//   3. 每一次跨档都要能解释：调用方拿 last_step() 打一行 `adaptive step=.. from=.. to=..`。
//
// 这个类**不碰编码器**：它只产出目标值。谁去 Configure、谁去请求 IDR 是会话层的事，
// 唯一的好处是这些判据可以在没有编码器、没有网络的地方被单测钉住。

#ifndef NYCDESK_MEDIA_ADAPTIVE_RATE_HPP_
#define NYCDESK_MEDIA_ADAPTIVE_RATE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/** 自适应能用的上下界与源信息，会话开始时就定下来。 */
struct AdaptiveLimits {
  /** 上限：与 CLI 的 --bitrate 一致（链路上限没变，变的只是"当前该发多少"）。 */
  std::uint32_t max_kbps{8000};
  /** 下限：再低就没有可用画面了。比这个更低只有降分辨率，不是继续压码率。 */
  std::uint32_t min_kbps{200};
  std::uint16_t max_fps{30};
  /** 采集源宽度：分辨率档位的上限由它决定（1920 源不该"升"到 2560）。 */
  std::uint32_t source_width{0};
  /** CLI 显式给的降规格上限（--max-width）；0 = 从源分辨率起算。 */
  std::uint32_t max_width{0};
};

struct AdaptiveTarget {
  std::uint32_t kbps{0};
  std::uint16_t fps{0};
  /** 目标宽度；0 = 不缩放（按源分辨率发）。 */
  std::uint32_t width{0};
};

/**
 * 每个分辨率档位的**码率地板**（Captain 2026-11-30 现场定的数）。
 *
 * 200 kbps 配 1920×1080 本身就不该存在：手机上那张 1080p 画面在 200 kbps 下是"糊成一团"，
 * 而用户看到的却是"目标码率 200"，会以为是链路问题。地板的含义是：**宁可停在某个分辨率
 * 不再往下降码率**，也不许为省带宽把画面糊成那样；真要更省，该降的是分辨率（那是有序的
 * 降档，用户能看出"变糊是因为降了分辨率"）。
 *
 * 按目标宽度取三档，分界落在**真实分辨率阶梯**上（2026-12-04 NYCD-128 按实测重算）：
 *   ≥1600 → 2300（1920 档）；≥900 → 1700（1280 / 1080 可视区 / 960）；其余 → 850（540 档）。
 * 依据与数字来源见 adaptive_rate.cpp 里 kFloor* 那段注释（1080 宽上文字可读需要实发
 * ≈1900 kbps，硬上限是目标的 1.15 倍，故目标地板 1650→1700）。
 * 旧表的分界（1600/1100）把手机竖屏最常见的 1080 判进 540 档 = 400 kbps（0.02 bpp）。
 */
std::uint32_t ResolutionBitrateFloor(std::uint32_t target_width) noexcept;

/** 「低于地板」的纠正结论（设置层与宿主启动层共用同一条规则）。 */
struct BitrateFloorDecision {
  /** 用户/CLI 要的码率。 */
  std::uint32_t requested_kbps{0};
  /** 该发的码率。与 requested 不同说明被抬到了地板。 */
  std::uint32_t effective_kbps{0};
  bool corrected{false};
};

/**
 * 把 `--bitrate` 拉到该分辨率档位的地板上，纠正方向固定为**保分辨率、抬码率**。
 *
 * 为什么不是"降分辨率到这条码率能负担的档"：降分辨率会静默改掉用户看到的画面尺寸，
 * 而抬码率只可能更清楚，方向是安全的；链路真的窄时，自适应会按
 * 码率 → 帧率 → 分辨率的顺序自己降（那时用户能从"分辨率变了"看出原因）。
 *
 * `requested_kbps == 0` 表示不限（CLI 没给值时另有默认 8000），不参与纠正。
 */
BitrateFloorDecision EnforceBitrateFloor(std::uint32_t target_width,
                                         std::uint32_t requested_kbps) noexcept;

/**
 * 按目标码率给的关键帧间距（帧），Captain 2026-12-01 定的三档。
 *
 * 依据是"一颗 IDR 值多少秒预算"：1080p 一颗关键帧 60–120 KB。码率越高，同样一颗 IDR
 * 占的比例越小，可以放得更疏；码率低到 800 kbps 以下时，一颗 100 KB 的 IDR 就是 1 秒预算，
 * 间距必须收紧到 25 帧，否则恢复延迟和码率抖动都会很难看。
 * 场景切换/丢包恢复/显式请求仍然**立刻**出 IDR，这个间距只管"周期性那一颗"。
 */
std::uint32_t KeyframeIntervalForKbps(std::uint32_t kbps) noexcept;

enum class AdaptiveStepKind : std::uint8_t {
  None = 0,
  Bitrate = 1,
  Fps = 2,
  Resolution = 3,
};

class AdaptiveRateController {
 public:
  explicit AdaptiveRateController(const AdaptiveLimits& limits);

  /**
   * 喂一次接收端反馈。返回 true = 目标变了（调用方必须重配编码器并请求一次 IDR）。
   *
   * `congestion_evidence` 是**本窗口的拥塞证据条数**（客户端报的序号跳空、发送队列积压、
   * 本端因队列满而丢掉的帧），由会话层的 feedback_gate 汇总；0 = 这一秒链路没出问题。
   * 它同时是「能不能拿帧率/分辨率换带宽」的唯一前提：没有积压证据时，一帧都不许降。
   *
   * interval_ms == 0 的样本必须被忽略：畸形样本没有可测量的量，混进来只会让目标乱动。
   */
  bool OnFeedback(std::uint64_t recv_bytes, std::uint32_t interval_ms, std::uint32_t recv_frames,
                  std::uint32_t congestion_evidence, std::uint16_t rtt_ms, std::uint64_t now_ms);

  const AdaptiveTarget& target() const { return target_; }
  /** 最近一次变化；调用方打完日志后可以不清零（下一次变化会覆盖）。 */
  AdaptiveStepKind last_step() const { return last_step_; }
  std::uint32_t last_from() const { return last_from_; }
  std::uint32_t last_to() const { return last_to_; }
  const char* last_reason() const { return last_reason_; }
  /** 最近一次实测码率（kbps），日志用。它不再是降档判据（见头注释第 2 条）。 */
  std::uint32_t measured_kbps() const { return measured_kbps_; }

  /**
   * 当前分辨率档位的码率地板（kbps）。
   *
   * 会话层拿它回答"为什么目标码率不再往下走了"：到底是到了全局下限（min_kbps），
   * 还是到了这块分辨率的地板（resolution_floor）—— 两者的处置完全不同。
   */
  std::uint32_t bitrate_floor_kbps() const noexcept;

  /** 最近一次降档是否被地板挡住（日志用；下一次变化会覆盖）。 */
  bool last_floor_hit() const { return last_floor_hit_; }

  /**
   * 补上源宽度（会话层拿到第一帧几何之后调）。
   *
   * 不补的后果是静默的：控制器建出来时 `source_width` 还是 0，分辨率档位表为空
   * （`widths_[0] == 0`），于是「降分辨率」这一步永远不生效，而地板的档位也按未知档算。
   * 宽高与给定值相同时是空操作。
   */
  void SetSourceWidth(std::uint32_t width) noexcept;

  /**
   * 改「这一轮最多输出多宽」（schema_rev 22：主控端按可视区上报，取代 --max-width）。
   *
   * 与 SetSourceWidth 的区别：那个补的是"源多大"，这个改的是"发多大"的**上限**。
   * 允许在会话中反复调用（手势结束就一次）：档位表按新上限重建，当前目标回到最高档，
   * 否则一次小的上限变化会让控制器卡在"比上限还低的旧档"上，画面比用户要的糊。
   *
   * 传 0 = 不设上限（按源宽度起算）。与当前值相同时是空操作 —— 视口没变的手势不会
   * 让控制器白算一遍并重建档位。
   */
  void SetMaxWidth(std::uint32_t width) noexcept;

  /**
   * 撤销分辨率降档（主控端上报可视区时调）。
   *
   * 为什么单列一个入口：可视区大小在一次会话里几乎不变，SetMaxWidth 的"变了才重建"那条
   * 路因此不会触发；而**每一次上报都是一次「用户要像素」的声明** —— 缩放到 1:1、放大看
   * 细节时，编码器还停在 960 宽就等于替用户把刚要到的那点清晰度又拿走了。
   * 返回 true = 档位真的回去了（调用方据此重配编码器并请求 IDR）。
   */
  bool RestoreResolution(std::uint64_t now_ms) noexcept;

 private:
  /** 分辨率档位（宽的绝对值）：下标越大越低。0 表示"按源分辨率"。 */
  void BuildResolutionLadder();
  void NoteChange(AdaptiveStepKind kind, std::uint32_t from, std::uint32_t to, const char* reason,
                  std::uint64_t now_ms);
  bool Degrade(std::uint64_t now_ms, const char* reason);
  bool Improve(std::uint64_t now_ms);

  AdaptiveLimits limits_;
  AdaptiveTarget target_;
  std::uint32_t resolution_level_{0};
  std::uint32_t fps_level_{0};
  std::uint32_t measured_kbps_{0};
  bool last_floor_hit_{false};
  /** 已收到的反馈样本数（前几个只记账，不做判断）。 */
  std::uint32_t samples_{0};
  /** 最近一个样本里的拥塞证据条数：帧率/分辨率降档的唯一前提。 */
  std::uint32_t last_evidence_{0};
  /**
   * 连续「没有拥塞证据」的样本数（= 连续这么多次"我们发的都到了、本端也没排队"）。
   *
   * 它取代了旧实现里那个 3 秒观察窗：升档要等的是"链路证明自己装得下"，
   * 不是"等够多久"。一次升档、一次降档、或两个样本之间断了太久都会把它清零（要重新证）。
   * 刻意**不**要求"实收 ≥ 目标×90%"：内容便宜时编码器本来就发不满目标，
   * 实测低不是链路窄的证据（理由与实测见 adaptive_rate.cpp 的 kHeadroomGapMs 那段）。
   */
  std::uint32_t headroom_streak_{0};
  /** 上一个样本的时刻（毫秒）：判「连续」用，见 kHeadroomGapMs。 */
  std::uint64_t last_feedback_ms_{0};
  /** 上次降档前的目标：升档不许超过它的 80%（只记**最高**的那一次，见 Degrade）。 */
  std::uint32_t peer_peak_kbps_{0};
  std::uint64_t last_change_ms_{0};
  /** 分辨率档位表（宽），下标 0 = 最高档。 */
  std::uint32_t widths_[3]{0, 0, 0};
  std::uint32_t width_count_{0};

  AdaptiveStepKind last_step_{AdaptiveStepKind::None};
  std::uint32_t last_from_{0};
  std::uint32_t last_to_{0};
  const char* last_reason_{"none"};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_ADAPTIVE_RATE_HPP_
