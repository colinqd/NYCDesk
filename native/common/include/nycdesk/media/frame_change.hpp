// 帧变化检测（静止判定）与**脏区**（dirty region）计算。
//
// 名字是刻意的：这里给的是「哪一片像素在变」的包围盒与统计，**不是编码器的 ROI**。
// Media Foundation 的 H.264 MFT 没有逐区域 QP 接口（见 region_filter.hpp 文件头），
// 本模块的输出只用于观测（日志/指标）与「要不要发这一帧」的判定，不参与编码决策。
// 早先文档里写成 ROI，会把读者引向「这里能给编码器划重点」的误解。
//
// 为什么判据不能是「整帧字节相同 / 整帧哈希」：真实桌面上「人眼认为没变」的画面处处在变 ——
// 驱动层的亚像素重绘、淡入淡出的末位色差、时钟/托盘小动效、视频播放器的一帧缓存。
// 整帧哈希对这类变化是 0/1 的：只要有一个像素差 1，哈希就完全不同。于是静止检测永远进不去，
// 30fps 照旧把每一条静止桌面都烧成 192 kbps（2026-11-30 用户的 24 KB/s 链路就是这么死掉的）。
//
// 两级判据：
//   1. **格级平均亮度差分**（快路径）：某个格子的平均亮度差超过 cell_threshold 就算脏块，
//      脏块数达到 min_dirty_blocks 才认为「画面在变」。噪声在格子内被平均掉，单像素抖动到不了阈值。
//   2. **像素级复核**（只在候选静止态跑）：格级平均对「细线移动、小字变色、小动画」不敏感 ——
//      一行 12px 的字只占一个 16px 格不到一成的像素，整行换色后格平均可能只差 3~5，低于阈值 6。
//      所以当快路径判「没变」时，再拿每格固定采样点上的 RGB 与基线逐个比，
//      单点任一通道差 ≥ edge_threshold 的格算「边缘脏块」；边缘脏块达到 edge_min_blocks 就翻回「有变化」。
//      复核只在候选静止态做：画面在动的时候快路径已经给出了结论，不必多花这一份。
//
// 为什么基线在**发送成功之后**才更新（Commit 与 Analyze 分离）：跳过的那些帧不能进基线。
// 基线代表「主控端屏幕上现在是什么」，主控端看到的是最后一次**发出去**的帧。把没发的帧
// 记进基线，下一刻的差异就以一个客户端从未见过的画面为参照 —— 画面会在「发了的帧」与
// 「没发的帧」之间来回跳，而且丢掉的正是「从最后一次发送到现在的全部变化」。
// 采样签名与格均值共用同一条基线语义（复核拿的是「主控端现在那张图」，不是上一帧）。

#ifndef NYCDESK_MEDIA_FRAME_CHANGE_HPP_
#define NYCDESK_MEDIA_FRAME_CHANGE_HPP_

#include <cstdint>
#include <vector>

namespace nycdesk {
namespace media {

struct ChangeConfig {
  // 分块边长（像素）。16 是一个折中：1080p 下 120x68 块，既让「拖一个窗口」点亮成百上千块，
  // 又不会让一块里的内容多到互相抵消（块越大，弱变化越容易被平均没）。
  std::uint32_t cell_px{16};
  // 单块平均亮度差的阈值（0..255，Y 平面口径）。默认 6 大约等于「同一块区域整体暗/亮了一点点」，
  // 低于它的差异在 H.264 里本来就编不出比特。
  std::uint8_t cell_threshold{6};
  // 脏块数阈值：不到这个数就认为画面没变。默认 2 —— 单块变化（闪烁的托盘图标）不值得一帧。
  std::uint32_t min_dirty_blocks{2};
  // 连续多少帧「无变化」才进入静止模式。进得早会在动画的间隙里反复进出，
  // 表现为码率抖动；进得晚则多耗几帧。3 帧 ≈ 100ms@30fps。
  std::uint32_t enter_static_frames{3};
  // 脏区包围盒按这个粒度向外取整（像素）。H.264 的宏块是 16x16，
  // 报出去的包围盒落在宏块边界上，上层拿它做任何决定都不会出现半宏块的区域。
  std::uint32_t bbox_align{16};
  // 像素级复核：单点在任一通道上差多少才算「变了」。24 落在「±1..3 的渲染抖动」与
  // 「换色/换字」之间；再低会把抗锯齿的亚像素重绘也算成变化。
  std::uint8_t edge_threshold{24};
  // 边缘脏块的下限（与 min_dirty_blocks 同口径）：单点变化仍不值得一帧。
  std::uint32_t edge_min_blocks{2};
  // 脏块分散到什么程度就不再报包围盒：连通域数 ≥ 此值且包围盒面积 > dirty_area * gain 时，
  // 包围盒会「两角各一小块 → 覆盖大半屏」，这个包围盒没有信息量，改报整帧。
  std::uint32_t scattered_min_regions{3};
  double scattered_bbox_gain{3.0};
};

struct ChangeResult {
  bool changed{false};  // 这一帧是否算「有变化」（格级或像素级复核任一成立）

  // 变化量的统计。命名统一用 dirty_*：它们是「脏了多少」，不是「要给编码器划哪块」。
  std::uint32_t dirty_block_count{0};  // 格级判为脏的块数
  std::uint32_t total_blocks{0};       // 本次检测的块总数（尺寸变化时会变）
  std::uint32_t dirty_regions_count{0};  // 脏块的 8 邻域连通域数（「几处地方在动」）
  double dirty_area_ratio{0.0};          // 脏块实际覆盖面积 / 整帧面积（0..1）
  double dirty_bbox_area_ratio{0.0};     // 包围盒面积 / 整帧面积（0..1）
  double dirty_motion_score{0.0};        // 脏块上「变化幅度」的加权平均 / 255（0..1）

  // 像素级复核的结果（只在候选静止态跑；没跑时 edge_checked=false 且计数为 0）。
  bool edge_checked{false};
  std::uint32_t edge_block_count{0};

  // 脏区包围盒（像素坐标，按 bbox_align 对齐；无脏块时全 0）。
  std::uint32_t dirty_bbox_x{0};
  std::uint32_t dirty_bbox_y{0};
  std::uint32_t dirty_bbox_width{0};
  std::uint32_t dirty_bbox_height{0};
  // 脏块分散 → 包围盒没有信息量，这里按整帧报。调用方据此走全画面路径并打一行日志，
  // 不要拿一个「覆盖大半屏的包围盒」去当局部区域用。
  bool dirty_bbox_full_frame{false};
};

// 一帧接一帧地喂 BGRA，得到「变没变 + 脏区在哪」。
//
// 线程语义：不是线程安全的，也不该被两个采集源共用（基线是**一条会话的一个采集目标**）。
// 采集重建/切屏之后必须 Reset()，否则会拿新屏的帧去和旧屏的基线比，第一帧就判成「整屏都变了」
// —— 那个结论本身无害（大不了发一帧），但把它当成「画面在动」的持续判据就会让静止检测失效。
class FrameChangeDetector {
 public:
  FrameChangeDetector();
  explicit FrameChangeDetector(const ChangeConfig& config);

  // 与基线比较。首帧（或 Reset 之后、尺寸变化之后）返回 changed=true 且不留下脏区：
  // 首帧没有基线可比，结论只能是「必须发」。
  //
  // 参数非法（空指针 / 宽高为 0 / stride 不足）返回 changed=false 且**不动基线**：
  // 这不是「画面没变」，是「没测」，调用方按自己的错误路径处理。
  ChangeResult Analyze(const std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                       std::uint32_t stride) noexcept;

  // 把最近一次 Analyze 的帧记为基线。只在**这一帧真的要发给主控端**之后调用。
  void Commit() noexcept;

  // 丢掉基线（下一帧 Analyze 必返回 changed=true）。
  void Reset() noexcept;

  // 已经连续多少帧判为「无变化」。
  std::uint32_t static_streak() const noexcept { return static_streak_; }
  // 是否已进入静止模式（连续无变化帧数达到 enter_static_frames）。
  bool static_mode() const noexcept { return static_streak_ >= config_.enter_static_frames; }
  bool has_baseline() const noexcept { return baseline_valid_; }
  const ChangeConfig& config() const noexcept { return config_; }
  std::uint32_t grid_width() const noexcept { return grid_width_; }
  std::uint32_t grid_height() const noexcept { return grid_height_; }
  // 基线签名的字节数（内存预算用：每格 samples_per_cell 个采样点 × 3 通道）。
  std::size_t signature_bytes() const noexcept { return baseline_signature_.size(); }

  // 每个格子采多少个点（每边）：5x5 = 25。为什么不是 4x4：细线只占一格的一列像素，
  // 采样越密越不容易「正好都没踩到」；25 点在一格 256 像素里已经够用，代价见报告里的 CPU 数字。
  static constexpr std::uint32_t kSamplesPerSide = 5;
  static constexpr std::uint32_t kSamplesPerCell = kSamplesPerSide * kSamplesPerSide;

 private:
  void BuildGrid(const std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                 std::uint32_t stride) noexcept;
  // 由脏块掩码算出连通域数、面积比、包围盒、变化幅度。mask 非空时用它，空时用 current_dirty_。
  void ComputeGeometry(std::uint32_t width, std::uint32_t height) noexcept;

  ChangeConfig config_;
  std::vector<std::uint8_t> current_;    // 当前帧的降采样亮度格
  std::vector<std::uint8_t> baseline_;   // 最近一次发送成功的帧的亮度格
  // 每格 kSamplesPerCell 个采样点的 RGB（3 字节/点），与亮度格共用 Commit 语义。
  std::vector<std::uint8_t> current_signature_;
  std::vector<std::uint8_t> baseline_signature_;
  std::vector<std::uint8_t> dirty_mask_;   // 每格一个标记，复算几何时复用
  std::vector<std::uint8_t> magnitude_;    // 每格的「变化幅度」（0..255）：脏块加权平均用
  std::vector<std::uint32_t> flood_stack_;  // 连通域洪水填充的显式栈（避免递归爆栈）
  ChangeResult pending_;                    // 本次检测结果（ComputeGeometry 往里填几何字段）
  std::uint32_t grid_width_{0};
  std::uint32_t grid_height_{0};
  std::uint32_t frame_width_{0};
  std::uint32_t frame_height_{0};
  std::uint32_t static_streak_{0};
  bool baseline_valid_{false};
};

/**
 * 「指针动过就必须出一帧」的判据（2026-12-09 NYCD-200）。
 *
 * 为什么它必须是一个独立的纯函数：被控端把光标烘焙进帧时，指针的位置就是画面的一部分，
 * 而静止判定是按像素差异做的 —— 一次只移动光标、背景没变的帧可能落在阈值以下
 * （细描边被格子均值摊平、25 个采样点又没踩中），于是被当成「没变」丢掉。
 * 用户看到的是「点击落地、指针不跟随」：按钮走输入通道，画面上却停在旧位置。
 *
 * 三个输入都是事实而不是阈值：后端有没有把光标画进帧、指针最后一次真的落地是什么时候、
 * 最后一次发帧是什么时候。`last_pointer_move_us > last_tx_us` = 此后还没发过帧。
 * 不烘焙光标的后端（X11 / 桌面壳自己叠本地光标）一律不看这条：那里的指针不在帧里。
 */
inline bool PointerNeedsFrame(bool cursor_baked, std::uint64_t last_pointer_move_us,
                             std::uint64_t last_tx_us) noexcept {
  if (!cursor_baked || last_pointer_move_us == 0) {
    return false;
  }
  return last_pointer_move_us > last_tx_us;
}

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FRAME_CHANGE_HPP_
