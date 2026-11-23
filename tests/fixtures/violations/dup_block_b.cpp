// NYCDesk CI 违规夹具 B：与 dup_block_a.cpp 近乎逐行相同（故意复制）。
// 用途：python tools/ci/runall.py --selftest 必须打印 DETECTED dup_block_b.cpp。
// 本文件不参与任何构建，仅作门禁自测输入；调试时请勿"修复"它（否则门禁自测会失效）。

#include <cstdint>
#include <cstring>
#include <vector>

namespace nycdesk_fixture_copy {

struct FrameSurface {
  std::uint8_t* data{nullptr};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t stride{0};
  std::uint64_t timestamp_us{0};
};

struct SurfaceStats {
  std::uint64_t inspected_pixels{0};
  std::uint64_t dark_pixels{0};
  double mean_luma{0.0};
  double luma_stddev{0.0};
};

inline std::uint8_t LumaOf(std::uint32_t pixel) {
  const std::uint32_t blue = pixel & 0xFFu;
  const std::uint32_t green = (pixel >> 8u) & 0xFFu;
  const std::uint32_t red = (pixel >> 16u) & 0xFFu;
  return static_cast<std::uint8_t>((red * 77u + green * 150u + blue * 29u) >> 8u);
}

inline SurfaceStats InspectSurface(const FrameSurface& surface, std::uint32_t stride_px, std::uint8_t black_luma) {
  SurfaceStats stats;
  if (surface.data == nullptr || surface.width == 0 || surface.height == 0) {
    return stats;
  }
  const std::uint32_t step_x = stride_px == 0 ? 1u : stride_px;
  const std::uint32_t step_y = stride_px == 0 ? 1u : stride_px;
  double sum = 0.0;
  double sum_squares = 0.0;
  for (std::uint32_t y = 0; y < surface.height; y += step_y) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(surface.data + static_cast<std::size_t>(y) * surface.stride);
    for (std::uint32_t x = 0; x < surface.width; x += step_x) {
      const std::uint8_t luma = LumaOf(row[x]);
      sum += static_cast<double>(luma);
      sum_squares += static_cast<double>(luma) * static_cast<double>(luma);
      ++stats.inspected_pixels;
      if (luma <= black_luma) {
        ++stats.dark_pixels;
      }
    }
  }
  if (stats.inspected_pixels == 0) {
    return stats;
  }
  const double count = static_cast<double>(stats.inspected_pixels);
  stats.mean_luma = sum / count;
  const double variance = (sum_squares / count) - (stats.mean_luma * stats.mean_luma);
  stats.luma_stddev = variance > 0.0 ? variance : 0.0;
  return stats;
}

inline bool LooksBlank(const SurfaceStats& stats, double min_non_black_ratio, double min_stddev) {
  if (stats.inspected_pixels == 0) {
    return true;
  }
  const double non_black = 1.0 - (static_cast<double>(stats.dark_pixels) / static_cast<double>(stats.inspected_pixels));
  if (non_black < min_non_black_ratio) {
    return true;
  }
  return stats.luma_stddev < min_stddev;
}

}  // namespace nycdesk_fixture_copy
