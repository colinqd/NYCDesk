// quality 单测：固定公式的数值锚点（探针与会话端共用同一份实现）。
//
// 只测「输入 → 输出」的确定性结果，不测浮点末位：口径是 PSNR 两位小数、SSIM 四位小数。

#include <cmath>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/media/quality.hpp"

namespace {

using nycdesk::media::AccumulateYPlane;
using nycdesk::media::NonBlackRatioY;
using nycdesk::media::PsnrY;
using nycdesk::media::SsimY;
using nycdesk::media::YPlaneQuality;

constexpr std::uint32_t kWidth = 32;
constexpr std::uint32_t kHeight = 32;

}  // namespace

TEST(quality_identical_planes_are_perfect) {
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight, 128);
  YPlaneQuality quality;
  AccumulateYPlane(pixels.data(), kWidth, pixels.data(), kWidth, kWidth, kHeight, &quality);
  CHECK_NEAR(PsnrY(quality), 100.0, 1e-9);
  CHECK_NEAR(SsimY(quality), 1.0, 1e-9);
  CHECK_NEAR(NonBlackRatioY(quality), 1.0, 1e-9);
}

TEST(quality_black_plane_has_zero_non_black_ratio) {
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight, 0);
  YPlaneQuality quality;
  AccumulateYPlane(pixels.data(), kWidth, pixels.data(), kWidth, kWidth, kHeight, &quality);
  CHECK_NEAR(NonBlackRatioY(quality), 0.0, 1e-9);
  CHECK_NEAR(PsnrY(quality), 100.0, 1e-9);
}

TEST(quality_single_sample_error_matches_psnr_formula) {
  std::vector<std::uint8_t> decoded(static_cast<std::size_t>(kWidth) * kHeight, 100);
  std::vector<std::uint8_t> reference(decoded);
  reference[0] = 101;  // 一个样本误差 1
  YPlaneQuality quality;
  AccumulateYPlane(decoded.data(), kWidth, reference.data(), kWidth, kWidth, kHeight, &quality);

  const double mse = 1.0 / static_cast<double>(kWidth * kHeight);
  // 直接按公式重算一遍，避免把实现里的常数抄进断言。
  const double psnr = 10.0 * std::log10(255.0 * 255.0 / mse);
  CHECK_NEAR(PsnrY(quality), psnr, 1e-9);
  // 单点误差只会让 SSIM 略低于 1，但仍应非常接近 1。
  CHECK(SsimY(quality) > 0.99);
  CHECK(SsimY(quality) < 1.0);
}

TEST(quality_stride_is_honoured) {
  // 每行末尾带 3 字节填充：解码与参考的 stride 不同，结果仍必须是"完全一致"。
  constexpr std::uint32_t kDecodedStride = kWidth + 3;
  constexpr std::uint32_t kReferenceStride = kWidth + 5;
  std::vector<std::uint8_t> decoded(static_cast<std::size_t>(kDecodedStride) * kHeight, 0xEE);
  std::vector<std::uint8_t> reference(static_cast<std::size_t>(kReferenceStride) * kHeight, 0x11);
  for (std::uint32_t row = 0; row < kHeight; ++row) {
    for (std::uint32_t col = 0; col < kWidth; ++col) {
      const std::uint8_t value = static_cast<std::uint8_t>((row * kWidth + col) % 251u);
      decoded[static_cast<std::size_t>(row) * kDecodedStride + col] = value;
      reference[static_cast<std::size_t>(row) * kReferenceStride + col] = value;
    }
  }
  YPlaneQuality quality;
  AccumulateYPlane(decoded.data(), kDecodedStride, reference.data(), kReferenceStride, kWidth,
                   kHeight, &quality);
  CHECK_NEAR(PsnrY(quality), 100.0, 1e-9);
  CHECK_NEAR(SsimY(quality), 1.0, 1e-9);
}
