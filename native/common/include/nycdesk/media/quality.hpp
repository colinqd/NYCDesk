// Y 平面画质指标：PSNR / SSIM / 非黑占比（与 P1-5 探针同一口径）。
//
// 为什么放在 common：探针（离线验收）与会话端（端到端验收）必须用同一份公式，
// 否则「探针 56.35 dB、会话 50 dB」会被误读成链路问题，其实只是两套实现。
//
// 口径（与 mf_decode_probe 首版逐行一致）：
//   * PSNR：所有帧 Y 平面样本的全局 MSE → 10*log10(255^2/mse)；mse==0 记 100。
//   * SSIM：8×8 非重叠块（C1=(0.01*255)^2, C2=(0.03*255)^2），块均值再对帧取均值。
//   * 非黑占比：解码 Y > 24 的样本占全部样本的比例。

#ifndef NYCDESK_MEDIA_QUALITY_HPP_
#define NYCDESK_MEDIA_QUALITY_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

struct YPlaneQuality {
  double y_sse{0.0};
  std::uint64_t y_samples{0};
  double ssim_sum{0.0};
  std::uint64_t ssim_frames{0};
  std::uint64_t non_black{0};
  std::uint64_t y_total{0};
};

// 比较一帧解码 Y 与参考 Y，把结果累加进 totals。
// 宽/高不足 8 像素时只累加 PSNR 与非黑占比（SSIM 没有完整块）。
void AccumulateYPlane(const std::uint8_t* /*decoded*/, std::uint32_t /*stride*/,
                      const std::uint8_t* /*reference*/, std::uint32_t /*ref_stride*/,
                      std::uint32_t /*width*/, std::uint32_t /*height*/,
                      YPlaneQuality* /*totals*/) noexcept;

double PsnrY(const YPlaneQuality& /*quality*/) noexcept;
double SsimY(const YPlaneQuality& /*quality*/) noexcept;
double NonBlackRatioY(const YPlaneQuality& /*quality*/) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_QUALITY_HPP_
