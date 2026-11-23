// Y 平面指标实现。与 mf_decode_probe 首版公式逐行一致（数值口径不允许漂移）。

#include "nycdesk/media/quality.hpp"

#include <cmath>
#include <cstddef>

namespace nycdesk {
namespace media {
namespace {

constexpr double kPsnrMax = 100.0;
constexpr double kSsimC1 = 6.5025;   // (0.01*255)^2
constexpr double kSsimC2 = 58.5225;  // (0.03*255)^2
constexpr double kBlockSamples = 64.0;
constexpr int kBlockSide = 8;
constexpr int kNonBlackThreshold = 24;

}  // namespace

void AccumulateYPlane(const std::uint8_t* decoded, std::uint32_t stride,
                      const std::uint8_t* reference, std::uint32_t ref_stride, std::uint32_t width,
                      std::uint32_t height, YPlaneQuality* totals) noexcept {
  if (decoded == nullptr || reference == nullptr || totals == nullptr || width == 0 || height == 0) {
    return;
  }

  // 全局 MSE + 非黑占比。
  for (std::uint32_t row = 0; row < height; ++row) {
    const std::uint8_t* decoded_row = decoded + static_cast<std::size_t>(row) * stride;
    const std::uint8_t* reference_row = reference + static_cast<std::size_t>(row) * ref_stride;
    for (std::uint32_t col = 0; col < width; ++col) {
      const double difference =
          static_cast<double>(decoded_row[col]) - static_cast<double>(reference_row[col]);
      totals->y_sse += difference * difference;
      if (decoded_row[col] > kNonBlackThreshold) {
        ++totals->non_black;
      }
    }
  }
  const std::uint64_t samples = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
  totals->y_samples += samples;
  totals->y_total += samples;

  // 8×8 非重叠块 SSIM，丢弃右侧/底部不足 8 像素的边缘。
  double block_sum = 0.0;
  std::uint64_t blocks = 0;
  for (std::uint32_t by = 0; by + kBlockSide <= height; by += kBlockSide) {
    for (std::uint32_t bx = 0; bx + kBlockSide <= width; bx += kBlockSide) {
      double sum_x = 0.0;
      double sum_y = 0.0;
      double sum_xx = 0.0;
      double sum_yy = 0.0;
      double sum_xy = 0.0;
      for (int y = 0; y < kBlockSide; ++y) {
        const std::uint8_t* decoded_row =
            decoded + static_cast<std::size_t>(by + static_cast<std::uint32_t>(y)) * stride + bx;
        const std::uint8_t* reference_row = reference +
                                            static_cast<std::size_t>(by + static_cast<std::uint32_t>(y)) *
                                                ref_stride +
                                            bx;
        for (int x = 0; x < kBlockSide; ++x) {
          const double a = static_cast<double>(decoded_row[x]);
          const double b = static_cast<double>(reference_row[x]);
          sum_x += a;
          sum_y += b;
          sum_xx += a * a;
          sum_yy += b * b;
          sum_xy += a * b;
        }
      }
      const double mu_x = sum_x / kBlockSamples;
      const double mu_y = sum_y / kBlockSamples;
      double var_x = sum_xx / kBlockSamples - mu_x * mu_x;
      double var_y = sum_yy / kBlockSamples - mu_y * mu_y;
      const double cov = sum_xy / kBlockSamples - mu_x * mu_y;
      if (var_x < 0.0) {
        var_x = 0.0;
      }
      if (var_y < 0.0) {
        var_y = 0.0;
      }
      const double numerator = (2.0 * mu_x * mu_y + kSsimC1) * (2.0 * cov + kSsimC2);
      const double denominator =
          (mu_x * mu_x + mu_y * mu_y + kSsimC1) * (var_x + var_y + kSsimC2);
      block_sum += denominator > 0.0 ? numerator / denominator : 1.0;
      ++blocks;
    }
  }
  if (blocks > 0) {
    totals->ssim_sum += block_sum / static_cast<double>(blocks);
    ++totals->ssim_frames;
  }
}

double PsnrY(const YPlaneQuality& quality) noexcept {
  if (quality.y_samples == 0) {
    return 0.0;
  }
  const double mse = quality.y_sse / static_cast<double>(quality.y_samples);
  if (mse <= 0.0) {
    return kPsnrMax;
  }
  return 10.0 * std::log10((255.0 * 255.0) / mse);
}

double SsimY(const YPlaneQuality& quality) noexcept {
  return quality.ssim_frames == 0 ? 0.0
                                  : quality.ssim_sum / static_cast<double>(quality.ssim_frames);
}

double NonBlackRatioY(const YPlaneQuality& quality) noexcept {
  return quality.y_total == 0 ? 0.0
                              : static_cast<double>(quality.non_black) /
                                    static_cast<double>(quality.y_total);
}

}  // namespace media
}  // namespace nycdesk
