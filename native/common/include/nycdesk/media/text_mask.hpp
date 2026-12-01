// 文字/边缘区域检测（梯度 + 连通域，不做 OCR）。
//
// 目的是给编码前的区域处理提供一张「哪些地方是字」的图：低码率下 H.264 的量化误差
// 最先吃掉的就是细笔画的边缘，而文字是屏幕上**最不能糊**的东西（用户要读它）。
//
// 三条刻意的取舍：
//   * 不引 OCR、不做字符识别：这里只回答「这块区域像不像文字/高对比边缘」，
//     判错的代价只是「多锐化了一块渐变」或「少锐化了一行小字」，不会导致内容错误；
//   * 判据是**块级**的（默认 8x8），不是像素级：像素级梯度掩码会把锐化做成锯齿，
//     而块级掩码在实现上只需要一次连通域，代价与复杂度都低一个数量级；
//   * 连通域只用来**剔除孤立块**（一个窗口边框、一颗滚动条、一位噪点），
//     不追求把同一段文字连成一个整体 —— 字形本身在 8px 块上就是断续的。

#ifndef NYCDESK_MEDIA_TEXT_MASK_HPP_
#define NYCDESK_MEDIA_TEXT_MASK_HPP_

#include <cstdint>
#include <vector>

namespace nycdesk {
namespace media {

struct TextMaskConfig {
  // 检测块边长（8 与常见字号的字形笔画尺度相当：一块里既装得下几笔，又不会把
  // 两行字之间的空白也算进来）。
  std::uint32_t cell_px{8};
  // 块内平均梯度（|dx|+|dy|，Y 平面口径，0..510）的阈值。平涂区域 <2，纯色渐变 2..8，
  // 抗锯齿文字笔画 30..120。默认取 20：落在「渐变」与「字」之间。
  std::uint8_t edge_threshold{20};
  // 块内亮度标准差的下限。只有梯度没有对比度的区域（例如大面积细纹理壁纸）不该被当成文字。
  std::uint8_t contrast_threshold{12};
  // 连通域最小块数：更小的连通域按噪声剔除。
  std::uint32_t min_component_cells{3};
  // 最多回报多少个连通域包围盒（掩码本身不受这个上限影响）。
  std::uint32_t max_regions{64};
  // 块内「主导亮度」占比的下限：文字块的直方图是**双峰**的（大片背景 + 一笔墨色），
  // 背景那一峰通常占 60% 以上；照片/纹理/高频噪声是单峰弥散，最大的一格很低。
  // 这条判据是为副作用加的：没有它，8 Mbps 下把一张带细颗粒的照片当文字锐化，
  // SSIM 从 0.9646 掉到 0.8695、平坦区噪声放大约 4.8 倍（2026-11-30 实测）。
  double min_background_ratio{0.35};
  // 「墨色」占比的下限：离开主导亮度 ≥ 48 个灰度级的采样点比例。文字是**双峰且远离**的
  // （背景 + 深墨），高斯型颗粒噪声只有单峰（远离主导值的采样点只有千分之几）。
  // 这条比 min_background_ratio 更利：0.35 的占比在噪声图上偶尔能凑到，但凑不出墨色。
  double min_ink_ratio{0.10};
};

// 一个文字连通域的包围盒（像素坐标，含边界）。
struct TextRegion {
  std::uint32_t x{0};
  std::uint32_t y{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t cells{0};
};

// 文字覆盖率（文字块占全帧的比例）的双阈值滞回：进入用**高**阈值、退出用**低**阈值。
//
// 为什么要它而不是「覆盖率 > 0 就保护」：单阈值下，一帧覆盖率 4.9%、下一帧 5.1% 的抖动会让
// 「改编码器输入像素」这条路径逐帧开关 —— 主控端看到的是字一会儿锐、一会儿糊，比一直
// 不保护更糟。滞回把这段抖动吃进中间带：≥ enter 才开，< exit 才关，中间保持。
//
// 阈值怎么定的（实测覆盖率，1920x1080，见报告）：密排文字页 12.7%、彩色小字页 16.3%、
// 照片页 0.0%（新掩码把纹理挡住了）。所以 4% 进入、1.5% 退出：普通 UI（标签/工具栏）
// 落在 2~8%，能进；纯图/桌面在 0%，进不来。
class TextCoverageGate {
 public:
  explicit TextCoverageGate(double enter_ratio = 0.04, double exit_ratio = 0.015) noexcept;

  // 喂这一帧的文字覆盖率，返回「这一帧该不该做区域处理」。
  bool Update(double coverage) noexcept;
  bool active() const noexcept { return active_; }
  void Reset() noexcept { active_ = false; }
  double enter_ratio() const noexcept { return enter_ratio_; }
  double exit_ratio() const noexcept { return exit_ratio_; }

 private:
  double enter_ratio_{0.04};
  double exit_ratio_{0.015};
  bool active_{false};
};

class TextMask {
 public:
  // 1 = 文字/边缘块，0 = 其余。尺寸 = cols() x rows()。
  const std::vector<std::uint8_t>& cells() const noexcept { return cells_; }
  const std::vector<TextRegion>& regions() const noexcept { return regions_; }
  std::uint32_t cols() const noexcept { return cols_; }
  std::uint32_t rows() const noexcept { return rows_; }
  std::uint32_t cell_px() const noexcept { return cell_px_; }
  bool cell_is_text(std::uint32_t cx, std::uint32_t cy) const noexcept {
    if (cx >= cols_ || cy >= rows_) {
      return false;
    }
    return cells_[static_cast<std::size_t>(cy) * cols_ + cx] != 0;
  }
  // 文字块占总块数的比例（0..1）。用于日志与「这一屏到底有没有字」的判断。
  double coverage() const noexcept;
  void Clear() noexcept;

  // 只有 DetectText 会写这些字段；测试夹具直接构造掩码时走 SetGrid。
  void SetGrid(std::uint32_t cols, std::uint32_t rows, std::uint32_t cell_px,
               std::vector<std::uint8_t> cells);

 private:
  friend void DetectText(const std::uint8_t*, std::uint32_t, std::uint32_t, std::uint32_t,
                         const TextMaskConfig&, TextMask*) noexcept;

  std::vector<std::uint8_t> cells_;
  std::vector<TextRegion> regions_;
  std::uint32_t cols_{0};
  std::uint32_t rows_{0};
  std::uint32_t cell_px_{0};
};

// 检测一帧 BGRA 里的文字/边缘区域。out 会被整体重写（不会保留上一帧的残留）。
//
// 参数非法（空指针 / 宽高为 0 / stride 不足）时 out 被清空并直接返回：
// 空掩码的含义是「这一帧不做区域处理」，不是「这一帧没有字」—— 两者对调用方的
// 效果相同（不处理），所以不需要第二个错误通道。
void DetectText(const std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                std::uint32_t stride, const TextMaskConfig& config, TextMask* out) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_TEXT_MASK_HPP_
