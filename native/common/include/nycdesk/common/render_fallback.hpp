// 「首帧到底有没有呈现」的判据 + 渲染后端降级阶梯 —— 纯逻辑，不碰 OS。
//
// 为什么需要（NYCD-262）：NYCD-243 定案的现场是「Flutter 窗口整块空白，同一屏上 Chrome /
// 记事本正常」。引擎照常栅格化、`FlutterCompositorPresentLayers` 返回成功、`ext.flutter.
// inspector.screenshot` 能取出真实 UI —— 也就是说，**「引擎说画了」和「用户看到内容」是两件事**，
// 只有像素能分开它们。所以启动后必须按窗口像素自证一次首帧，判空才降级。
//
// 为什么判据不另写一套：`window_region_verdict.hpp` 里已经有「均匀面 vs 有内容」的判据
// （mean / stddev / non_black 三件套，14 条单测钉着）。这里只做它没有做的那一半 ——
// **判空之后怎么办**：哪一步降级、降到什么、日志怎么打。两套判据会让「实验台说空白、产品说
// 有内容」这种事发生，而那种分歧只在现场才会暴露。
//
// 为什么阶梯里有 kReinitSurface：空白的一个常见成因是「交换链建在了错的时刻」
// （窗口还没有显示器 / 尺寸还是 0 / 表面跟着 DPI 变了）。重建表面只要一次 resize，
// 代价比换渲染后端小得多，也**不改**引擎的任何设置，所以排在软件渲染前面。
//
// 为什么软件渲染放在第三级而不是第一级：Windows 嵌入层选哪套合成器**不看任何引擎开关**，
// 只看 `egl::Manager::Create()` 成不成功（flutter_windows_engine.cc: `egl_manager_ ?
// CompositorOpenGL : CompositorSoftware`）。也就是说 `--enable-software-rendering`
// 在 Windows 上并不直接切到软件合成；它能起作用的唯一情形是 EGL 起不来。
// 这个事实决定了两件事：①软件渲染不是「一定有效」的降级，必须再验一次像素；
// ②最后一级必须是 GDI 兜底 —— 它是唯一不依赖引擎呈现路径、能保证用户看到字的办法。
#ifndef NYCDESK_COMMON_RENDER_FALLBACK_HPP_
#define NYCDESK_COMMON_RENDER_FALLBACK_HPP_

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "nycdesk/common/window_region_verdict.hpp"

namespace nycdesk {

/// 与 `native/common/src/media/luma.hpp` 同权重（BT.601：R=0.299 G=0.587 B=0.114）。
/// 那是个平台私有头（src/ 下），runner 只 include include/，所以数值在这里再写一遍；
/// `render_fallback_test.cpp` 里有一条用例把两份实现逐值对齐，改一处漏一处会当场变红。
inline std::uint32_t LumaFromBgra(const std::uint8_t* bgra) {
  return (77u * bgra[2] + 150u * bgra[1] + 29u * bgra[0]) >> 8;
}

/// luma <= 该值算「黑」，与 BlackFrameConfig::luma_black 一致（limited range 黑电平 16）。
constexpr std::uint32_t kNonBlackLumaThreshold = 16;

/// 从一块 32bpp 的像素缓冲里按步长抽样，算 RegionSample。
/// `row_bytes` 是真实的行长（DIB 会是 4 字节对齐后的宽度，不能用 width*4 顶替）。
/// 采样步长 <= 0 时按短边/256 自动取（1920×1080 → 4），只为了把点数压在几万以内。
inline RegionSample SampleRegionFromBgra(const std::uint8_t* bgra, int width, int height, int row_bytes,
                                         int step = 0) {
  RegionSample sample;
  if (bgra == nullptr || width <= 0 || height <= 0 || row_bytes < width * 4) {
    return sample;
  }
  if (step <= 0) {
    const int shorter = width < height ? width : height;
    step = shorter / 256;
    if (step < 1) {
      step = 1;
    }
  }

  std::uint64_t count = 0;
  std::uint64_t sum = 0;
  std::uint64_t sum_sq = 0;
  std::uint64_t non_black = 0;
  for (int y = 0; y < height; y += step) {
    const std::uint8_t* row = bgra + static_cast<std::size_t>(y) * static_cast<std::size_t>(row_bytes);
    for (int x = 0; x < width; x += step) {
      const std::uint32_t luma = LumaFromBgra(row + static_cast<std::size_t>(x) * 4);
      sum += luma;
      sum_sq += static_cast<std::uint64_t>(luma) * luma;
      if (luma > kNonBlackLumaThreshold) {
        ++non_black;
      }
      ++count;
    }
  }
  if (count == 0) {
    return sample;
  }

  const double mean = static_cast<double>(sum) / static_cast<double>(count);
  const double variance = static_cast<double>(sum_sq) / static_cast<double>(count) - mean * mean;
  sample.measured = true;
  sample.mean = mean;
  sample.stddev = variance > 0.0 ? std::sqrt(variance) : 0.0;
  sample.non_black = static_cast<double>(non_black) / static_cast<double>(count);
  return sample;
}

/// 窗口首帧专用的判据：整块客户区**没有纹理**就是空白，不再过亮度门槛。
///
/// 为什么不直接用 `ClassifyRegionSample`：它的「均匀亮面」门槛是 250，那个数是给**视频帧**
/// 留 YUV 往返余量的。窗口像素是 DIB 原样取的，而浅色主题的空白窗常落在 #FAFAFA /
/// #FEF7FF（luma 249~252）——实测一块纯色空白窗因此被判成「有内容」，整条降级阶梯一次都
/// 没触发。窗口级的证据比视频帧干净，所以判据收紧到「有纹理才算内容」即可：
/// 真实界面哪怕大面积留白，文字、边框、圆角也会把 stddev 顶到 1.5 以上。
///
/// 这条判据单独用有一个已知假阳性（NYCD-435）：白屏上只要有一条 1px 的边线/标题栏残影，
/// stddev 就会被顶过 1.5 判成 Content。所以它必须和 PrintWindow 腿一起用 —— 见
/// CombineRenderHealthVerdicts 的否决规则，不要靠调高这个阈值来「修」。
constexpr double kWindowUniformStddev = 1.5;

inline RegionContent JudgeWindowFrame(const RegionSample& sample) {
  if (!sample.measured) {
    return RegionContent::NoData;
  }
  if (sample.stddev < kWindowUniformStddev) {
    return RegionContent::Blank;
  }
  if (sample.non_black <= kNoNonBlackRatio) {
    return RegionContent::Blank;
  }
  return RegionContent::Content;
}

/// 两条腿的判据合成：任一腿强判 Blank → Blank（否决），否则沿用屏幕腿的结论。
///
/// 为什么不让屏幕腿单方面推翻 PrintWindow 腿的 Blank（NYCD-435）：D3D 档首帧白屏时，
/// 屏幕腿可能因为一条 1px 的边线/标题栏残影把 stddev 顶过 kWindowUniformStddev，判成
/// Content；而 PrintWindow 腿按窗口合成树取到的是纯白，判 Blank。旧实现只看屏幕腿，
/// 于是不降级、窗口永远白屏。Blank 是「这块矩形没有可读内容」的强证据，任一腿给出
/// 都必须触发降级；Content 仍以屏幕腿为准（PrintWindow 腿只做否决，不做确认），
/// 这样屏幕腿抓不到帧（NoData）时仍按原口径降级，不会因为 PrintWindow 说 Content
/// 就把用户看不到的界面当成正常。
inline RegionContent CombineRenderHealthVerdicts(RegionContent screen, RegionContent printwindow) {
  if (screen == RegionContent::Blank || printwindow == RegionContent::Blank) {
    return RegionContent::Blank;
  }
  return screen;
}

/// 屏幕腿被别的窗口盖住时（另一块置顶/前台窗口压在我们客户区上），抓到的是**别人的像素**，
/// 那一轮不算证据：既不能判 Blank（会把好界面换成 GDI 面板），也不能判 Content。
/// 实测过一次：`SetForegroundWindow` 在后台进程里安静地失败，抓回来的是用户正在用的 IDE。
/// 所以「没暴露」时先跳过重试，跳过 kMaxOcclusionSkips 次仍没暴露才按 NoData 走（让阶梯继续，
/// 不能让一次遮挡把自证永久卡住）。
constexpr int kMaxOcclusionSkips = 3;

inline bool ShouldSkipHealthRound(bool exposed, int skips_so_far) {
  return !exposed && skips_so_far < kMaxOcclusionSkips;
}

/// 渲染后端阶梯。顺序即「代价从低到高、对用户的侵入从小到大」：
///   默认 GL/ANGLE → 重建表面 → 软件渲染 → GDI 兜底。
enum class RendererStage : std::uint8_t {
  kDefault = 0,           ///< 嵌入层默认路径（ANGLE/D3D11 + DWM 合成）
  kReinitSurface = 1,     ///< 一次性 resize 触发 view 销毁并重建 EGL 表面/交换链
  kSoftwareRenderer = 2,  ///< 重启引擎并带上软件渲染开关（Windows 上只在 EGL 起不来时有效）
  kGdiFallback = 3,       ///< 不经引擎：GDI 画一个最小可用界面，保证用户看得到字
};

/// 判空（或没抓到帧）就往下走一级；有内容就停在原地。
/// 注意 NoData 也要降级：首帧超时同样是「用户看不到东西」，和空白一样必须处理，
/// 但日志里 verdict=NoData 与 verdict=Blank 要能分开 —— 前者说明抓屏这一环出了问题。
inline RendererStage NextRendererStage(RendererStage current, RegionContent observed) {
  if (observed == RegionContent::Content) {
    return current;
  }
  switch (current) {
    case RendererStage::kDefault:
      return RendererStage::kReinitSurface;
    case RendererStage::kReinitSurface:
      return RendererStage::kSoftwareRenderer;
    case RendererStage::kSoftwareRenderer:
      return RendererStage::kGdiFallback;
    case RendererStage::kGdiFallback:
      return RendererStage::kGdiFallback;
  }
  return RendererStage::kGdiFallback;
}

/// 这一级是否已经由我们自己接管界面（GDI）。只有它不依赖引擎呈现。
inline bool RendererStagePresentsUi(RendererStage stage) {
  return stage == RendererStage::kGdiFallback;
}

/// 走到这一级是否必须**换一个进程**（而不是在同一个进程里换引擎）。
///
/// 软件渲染开关在引擎创建那一刻就被读走了，所以它必须换引擎；而**同进程换引擎**会留下
/// 两个半死的世界：旧引擎的 Dart 还在跑，它的插件通道已经跟着引擎没了（`tray_manager`
/// 0.5.3 还有进程级静态开关，新引擎根本注册不上托盘通道 —— 2026-12-22 现场：
/// `tray 装图标失败：MissingPluginException`），新引擎的 `main()` 又跑一遍（第二个宿主、
/// 第二份 DLL）。所以这一级改成重启进程：新进程的静态状态是干净的。
inline bool RequiresProcessRelaunch(RendererStage stage) {
  return stage == RendererStage::kSoftwareRenderer;
}

inline const char* RendererStageName(RendererStage stage) {
  switch (stage) {
    case RendererStage::kDefault:
      return "default";
    case RendererStage::kReinitSurface:
      return "reinit_surface";
    case RendererStage::kSoftwareRenderer:
      return "software";
    case RendererStage::kGdiFallback:
      return "gdi";
  }
  return "?";
}

/// 启动时可以用 NYCDESK_RENDERER=<这个名字> 强制某一级（支持排障：让用户直接试软件渲染）。
/// 认不出来的值返回 kDefault —— 拼错不该让程序起不来。
inline RendererStage RendererStageFromValue(std::string_view value) {
  if (value == "reinit_surface" || value == "reinit-surface") {
    return RendererStage::kReinitSurface;
  }
  if (value == "software") {
    return RendererStage::kSoftwareRenderer;
  }
  if (value == "gdi") {
    return RendererStage::kGdiFallback;
  }
  return RendererStage::kDefault;
}

namespace detail {

inline std::string FormatSampleFields(const RegionSample& sample) {
  if (!sample.measured) {
    return "measured=0";
  }
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "measured=1 mean=%.1f stddev=%.2f non_black=%.4f", sample.mean,
                sample.stddev, sample.non_black);
  return std::string(buffer);
}

}  // namespace detail

/// 每次自证一行。`verdict` 取 RegionContentName（NoData / Blank / Content）。
inline std::string FormatRenderHealthLog(RendererStage stage, RegionContent observed,
                                         const RegionSample& sample) {
  return "render_health stage=" + std::string(RendererStageName(stage)) +
         " verdict=" + RegionContentName(observed) + " " + detail::FormatSampleFields(sample);
}

/// 每条捕获腿各一行。屏幕腿是主判据，PrintWindow 腿是归因 + 否决：
/// 两条腿不一致本身就说明内容到了哪一层（见 runner/render_health_probe.h），
/// 合成规则见 CombineRenderHealthVerdicts。
inline std::string FormatRenderHealthLegLog(const char* leg, RendererStage stage, RegionContent observed,
                                            const RegionSample& sample) {
  return "render_health_leg leg=" + std::string(leg) + " stage=" + std::string(RendererStageName(stage)) +
         " verdict=" + RegionContentName(observed) + " " + detail::FormatSampleFields(sample);
}

/// 两条腿合成后的结论一行：把「屏幕腿说了什么、PrintWindow 腿说了什么、最后按哪条走」
/// 放在同一行，现场只贴这一行也能看出是不是否决触发的降级。
inline std::string FormatRenderHealthConsensusLog(RendererStage stage, RegionContent effective,
                                                  RegionContent screen, RegionContent printwindow) {
  return "render_health_consensus stage=" + std::string(RendererStageName(stage)) +
         " verdict=" + RegionContentName(effective) + " screen=" + RegionContentName(screen) +
         " printwindow=" + RegionContentName(printwindow);
}

/// 降级一行：谁、为什么、从哪到哪、当时的像素数。reason 用英文常量，便于 grep。
inline std::string FormatRendererFallbackLog(RendererStage from, RendererStage to, RegionContent observed,
                                             const RegionSample& sample) {
  return "renderer_fallback reason=first_frame_not_presented from=" + std::string(RendererStageName(from)) +
         " to=" + std::string(RendererStageName(to)) + " verdict=" + RegionContentName(observed) + " " +
         detail::FormatSampleFields(sample);
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_RENDER_FALLBACK_HPP_
