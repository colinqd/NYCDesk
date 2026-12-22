#include "nycdesk/unlock/secure_capture.hpp"

#include <cmath>

namespace nycdesk {
namespace unlock {

SecureCapturePath ChooseSecureCapturePath(bool secure_desktop, bool desktop_dup_ready,
                                          bool fullscreen_window) noexcept {
  // 普通桌面：BitBlt 一直是好的，换路径只会多一次失败重试。
  if (!secure_desktop) {
    return SecureCapturePath::kBitBlt;
  }
  // 安全桌面 + DDA 就绪：唯一能直接拿合成帧的路径。
  if (desktop_dup_ready) {
    return SecureCapturePath::kDesktopDup;
  }
  // DDA 没就绪：退 PrintWindow（需要有一个整屏窗口可画）。
  if (fullscreen_window) {
    return SecureCapturePath::kPrintWindow;
  }
  // 连窗口都没有：退回 BitBlt（至少不比现在差）。
  return SecureCapturePath::kBitBlt;
}

bool AcceptCompositedFrame(bool capture_ok, double luma, double min_luma) noexcept {
  if (!capture_ok) {
    return false;
  }
  return luma > min_luma;
}

double MeasureFrameLuma(const std::uint32_t* pixels, std::size_t width, std::size_t height,
                        std::size_t max_samples) noexcept {
  if (pixels == nullptr || width == 0 || height == 0) {
    return 0.0;
  }
  const std::size_t total = width * height;
  std::size_t step = 1;
  if (max_samples > 0 && total > max_samples) {
    step = total / max_samples;
  }
  unsigned long long sum = 0;
  std::size_t samples = 0;
  for (std::size_t index = 0; index < total; index += step) {
    const std::uint32_t pixel = pixels[index];
    sum += ((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu);
    ++samples;
  }
  if (samples == 0) {
    return 0.0;
  }
  return static_cast<double>(sum) / (3.0 * static_cast<double>(samples));
}

double MeasureFrameSpread(const std::uint32_t* pixels, std::size_t width, std::size_t height,
                          std::size_t max_samples) noexcept {
  if (pixels == nullptr || width == 0 || height == 0) {
    return 0.0;
  }
  const std::size_t total = width * height;
  std::size_t step = 1;
  if (max_samples > 0 && total > max_samples) {
    step = total / max_samples;
  }
  // 两遍：先求均值，再求方差。单遍 Welford 也行，但这里样本只有几千个，两遍更好读。
  double sum = 0.0;
  std::size_t samples = 0;
  for (std::size_t index = 0; index < total; index += step) {
    const std::uint32_t pixel = pixels[index];
    sum += (((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu)) / 3.0;
    ++samples;
  }
  if (samples == 0) {
    return 0.0;
  }
  const double mean = sum / static_cast<double>(samples);
  double variance = 0.0;
  for (std::size_t index = 0; index < total; index += step) {
    const std::uint32_t pixel = pixels[index];
    const double value = (((pixel >> 16) & 0xFFu) + ((pixel >> 8) & 0xFFu) + (pixel & 0xFFu)) / 3.0;
    variance += (value - mean) * (value - mean);
  }
  variance /= static_cast<double>(samples);
  return variance <= 0.0 ? 0.0 : (variance > 0.0 ? std::sqrt(variance) : 0.0);
}

bool FrameUsableAsBaseline(const std::uint32_t* pixels, std::size_t width, std::size_t height,
                           double min_spread) noexcept {
  return MeasureFrameSpread(pixels, width, height, 4096) >= min_spread;
}

const char* SecureCapturePathName(SecureCapturePath path) noexcept {
  switch (path) {
    case SecureCapturePath::kBitBlt:
      return "bitblt";
    case SecureCapturePath::kPrintWindow:
      return "printwindow";
    case SecureCapturePath::kDesktopDup:
      return "desktop_dup";
  }
  return "bitblt";
}

}  // namespace unlock
}  // namespace nycdesk
