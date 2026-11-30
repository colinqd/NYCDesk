// 帧变化检测（静止判定）与脏区（ROI）计算。
//
// 为什么判据不能是「整帧字节相同 / 整帧哈希」：真实桌面上「人眼认为没变」的画面处处在变 ——
// 驱动层的亚像素重绘、淡入淡出的末位色差、时钟/托盘小动效、视频播放器的一帧缓存。
// 整帧哈希对这类变化是 0/1 的：只要有一个像素差 1，哈希就完全不同。于是静止检测永远进不去，
// 30fps 照旧把每一条静止桌面都烧成 192 kbps（2026-11-30 用户的 24 KB/s 链路就是这么死掉的）。
//
// 判据改成「降采样亮度格的差分」，两件事同时成立才算一帧有变化：
//   1. 某个格子的**平均亮度**差超过 cell_threshold（噪声在格子内被平均掉，单像素抖动到不了阈值）；
//   2. 这样的脏块数达到 min_dirty_blocks（单块亮点 = 光标闪烁/通知角标，不值得为它发一整帧）。
//
// 为什么基线在**发送成功之后**才更新（Commit 与 Analyze 分离）：跳过的那些帧不能进基线。
// 基线代表「主控端屏幕上现在是什么」，主控端看到的是最后一次**发出去**的帧。把没发的帧
// 记进基线，下一刻的差异就以一个客户端从未见过的画面为参照 —— 画面会在「发了的帧」与
// 「没发的帧」之间来回跳，而且丢掉的正是「从最后一次发送到现在的全部变化」。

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
  // 报出去的 ROI 落在宏块边界上，上层拿它做任何决定都不会出现半宏块的区域。
  std::uint32_t roi_align{16};
};

struct ChangeResult {
  bool changed{false};            // 这一帧是否算「有变化」
  std::uint32_t dirty_blocks{0};  // 平均亮度差超阈值的块数
  std::uint32_t total_blocks{0};  // 本次检测的块总数（尺寸变化时会变）
  std::uint32_t roi_x{0};         // 脏区包围盒（像素坐标；无脏块时全 0）
  std::uint32_t roi_y{0};
  std::uint32_t roi_width{0};
  std::uint32_t roi_height{0};
  double dirty_ratio{0.0};  // dirty_blocks / total_blocks（0..1）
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

 private:
  void BuildGrid(const std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                 std::uint32_t stride) noexcept;

  ChangeConfig config_;
  std::vector<std::uint8_t> current_;   // 当前帧的降采样亮度格
  std::vector<std::uint8_t> baseline_;  // 最近一次发送成功的帧
  std::uint32_t grid_width_{0};
  std::uint32_t grid_height_{0};
  std::uint32_t frame_width_{0};
  std::uint32_t frame_height_{0};
  std::uint32_t static_streak_{0};
  bool baseline_valid_{false};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FRAME_CHANGE_HPP_
