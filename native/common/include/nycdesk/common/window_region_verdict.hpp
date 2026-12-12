// 「这块矩形到底有没有内容」的判据 —— 纯逻辑，不碰 OS，不碰像素缓冲。
//
// 为什么需要单独一层：NYCD-243 的现场是「远端看到我们的窗口是一块空白，其余桌面正常」。
// 能导致同样现象的原因至少三种，而它们的修法完全不同：
//   1. 窗口里根本没有内容（引擎没提交/没合成）→ 修引擎或换呈现路径；
//   2. 内容在合成器/覆盖平面上，显示器捕获读不到（独立翻转、MPO）→ 修捕获路径；
//   3. 捕获链路本身坏了 → 修捕获。
// 只跑一条捕获路径分不开这三种。判据必须来自**同一块矩形、不同捕获层**的对比：
// 窗口级捕获（WGC CreateForWindow）读的是 DWM 里属于这个窗口的表面；显示器级捕获
// （WGC/CreateForMonitor、GDI、DXGI Duplication）读的是合成后的桌面。三者对同一块矩形
// 给出不同结论，才能定位到具体一层。
//
// 纯白是合法的界面内容（本项目的浅色主题就是大面积接近 255），所以判「空白」不能只看
// 平均亮度：必须同时要求「没有纹理」（stddev 很小）且「均匀地亮或均匀地暗」。
// 这条规则和 black_frame 的分工：black_frame 判的是「不可用的全黑」，这里是「均匀面」，
// 两者阈值不同、用途不同，不能互相复用，否则要么把浅色界面误判成黑屏，要么漏掉纯白。
#ifndef NYCDESK_COMMON_WINDOW_REGION_VERDICT_HPP_
#define NYCDESK_COMMON_WINDOW_REGION_VERDICT_HPP_

#include <cstdint>

namespace nycdesk {

/// 一路捕获对同一块矩形给出的一帧统计。
/// `measured == false` 表示这一路没取到帧（Init/Acquire 失败或超时），不是「内容是黑的」。
struct RegionSample {
  bool measured = false;
  double mean = 0.0;       ///< 平均 luma（0..255）
  double stddev = 0.0;     ///< luma 标准差（纹理越少越小）
  double non_black = 0.0;  ///< 非黑像素占比（0..1）
};

enum class RegionContent : std::uint8_t {
  NoData = 0,  ///< 没取到帧 —— 不能据此说窗口是空的
  Blank = 1,   ///< 取到了，但整块是均匀的亮面或暗面：没有任何可读内容
  Content = 2, ///< 取到了，且有纹理/颜色：有内容
};

/// 「均匀白」的亮度下限。与 255 留出压缩噪声的余量（YUV 往返通常掉 1~3）。
constexpr double kUniformBrightLuma = 250.0;
/// 「均匀黑」的亮度上限。取得比 black_frame 的 12 更宽一点：这里只判「均匀无纹理」，
/// 具体黑屏降级仍由 black_frame 负责，两个阈值不共享。
constexpr double kUniformDarkLuma = 20.0;
/// 认为「没有纹理」的标准差上限。真实界面哪怕大面积留白，文字/边框也会把 stddev 顶到 5 以上。
constexpr double kUniformStddev = 1.5;
/// 认为「没有非黑像素」的占比阈值（与 BlackFrameDetector 的 2% 判据同量级）。
constexpr double kNoNonBlackRatio = 0.002;

inline RegionContent ClassifyRegionSample(const RegionSample& sample) {
  if (!sample.measured) {
    return RegionContent::NoData;
  }
  // 均匀暗面：几乎没有非黑像素，或纹理消失且亮度很低。
  if (sample.non_black <= kNoNonBlackRatio) {
    return RegionContent::Blank;
  }
  // 均匀亮面：纯白界面和「引擎没画」在像素上完全一样，只能靠纹理区分。
  // 注意这里是 `&&`：大面积留白但有文字的界面 stddev 会明显高于 kUniformStddev。
  if (sample.stddev < kUniformStddev && sample.mean >= kUniformBrightLuma) {
    return RegionContent::Blank;
  }
  if (sample.stddev < kUniformStddev && sample.mean <= kUniformDarkLuma) {
    return RegionContent::Blank;
  }
  return RegionContent::Content;
}

/// 同一块矩形的**窗口捕获**与**显示器捕获**放在一起判。
enum class RegionComparison : std::uint8_t {
  CaptureFailed = 0,     ///< 两路都没取到帧：先修捕获，别谈内容
  NoContent = 1,         ///< 所有取到的路都是均匀面：窗口里没有内容（引擎/合成问题）
  WindowOnlyContent = 2, ///< 窗口捕获有内容、显示器捕获没有：内容在窗口表面，没进合成（覆盖层/独立翻转）
  DisplayOnlyContent = 3,///< 显示器有内容、窗口捕获没有：窗口级捕获路径有问题，桌面是好的
  AllContent = 4,        ///< 都有内容
  Partial = 5,           ///< 只测了一路（或窗口捕获那一路缺失），不足以定位
};

inline RegionComparison CompareRegionSamples(const RegionSample& window, const RegionSample& display) {
  const RegionContent window_content = ClassifyRegionSample(window);
  const RegionContent display_content = ClassifyRegionSample(display);
  if (window_content == RegionContent::NoData && display_content == RegionContent::NoData) {
    return RegionComparison::CaptureFailed;
  }
  if (window_content == RegionContent::NoData || display_content == RegionContent::NoData) {
    // 只测到一路。窗口那一路缺失时无法判断「内容在不在窗口表面」；
    // 显示器那一路缺失时也分不清是覆盖层还是没画。都归为证据不足。
    const RegionContent measured =
        window_content == RegionContent::NoData ? display_content : window_content;
    if (measured == RegionContent::Blank) {
      return RegionComparison::NoContent;
    }
    return RegionComparison::Partial;
  }
  if (window_content == RegionContent::Blank && display_content == RegionContent::Blank) {
    return RegionComparison::NoContent;
  }
  if (window_content == RegionContent::Content && display_content == RegionContent::Blank) {
    return RegionComparison::WindowOnlyContent;
  }
  if (window_content == RegionContent::Blank && display_content == RegionContent::Content) {
    return RegionComparison::DisplayOnlyContent;
  }
  return RegionComparison::AllContent;
}

inline const char* RegionContentName(RegionContent content) {
  switch (content) {
    case RegionContent::NoData:
      return "NoData";
    case RegionContent::Blank:
      return "Blank";
    case RegionContent::Content:
      return "Content";
  }
  return "?";
}

inline const char* RegionComparisonName(RegionComparison comparison) {
  switch (comparison) {
    case RegionComparison::CaptureFailed:
      return "capture-failed";
    case RegionComparison::NoContent:
      return "no-content";
    case RegionComparison::WindowOnlyContent:
      return "window-only-content";
    case RegionComparison::DisplayOnlyContent:
      return "display-only-content";
    case RegionComparison::AllContent:
      return "all-content";
    case RegionComparison::Partial:
      return "partial";
  }
  return "?";
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_WINDOW_REGION_VERDICT_HPP_
