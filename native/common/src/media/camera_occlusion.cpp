// 摄像头遮挡检测实现（NYCD-446）。

#include "nycdesk/media/camera_occlusion.hpp"

#include <cmath>
#include <cstddef>

#include "luma.hpp"

namespace nycdesk {
namespace media {
namespace {

constexpr std::uint32_t kBytesPerPixelBgra = 4;

bool FrameValid(const FrameBuffer& frame) noexcept {
  if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
    return false;
  }
  const std::size_t row_bytes = static_cast<std::size_t>(frame.width) * kBytesPerPixelBgra;
  if (frame.stride < row_bytes) {
    return false;
  }
  const std::size_t needed =
      static_cast<std::size_t>(frame.stride) * static_cast<std::size_t>(frame.height - 1) + row_bytes;
  return frame.size >= needed;
}

}  // namespace

CameraOcclusionStats MeasureCameraOcclusion(const FrameBuffer& frame,
                                            const CameraOcclusionConfig& config) {
  CameraOcclusionStats stats{};
  if (!FrameValid(frame) || frame.format != PixelFmt::BGRA8) {
    return stats;
  }
  const std::uint32_t step = config.sample_step == 0 ? 1u : config.sample_step;
  double sum = 0.0;
  double sum_sq = 0.0;
  std::uint64_t count = 0;
  for (std::uint32_t y = 0; y < frame.height; y += step) {
    const std::uint8_t* row = frame.data + static_cast<std::size_t>(y) * frame.stride;
    for (std::uint32_t x = 0; x < frame.width; x += step) {
      const std::uint32_t luma = detail::LumaOf(row + static_cast<std::size_t>(x) * kBytesPerPixelBgra);
      const double value = static_cast<double>(luma);
      sum += value;
      sum_sq += value * value;
      ++count;
    }
  }
  if (count == 0) {
    return stats;
  }
  const double mean = sum / static_cast<double>(count);
  double variance = sum_sq / static_cast<double>(count) - mean * mean;
  if (variance < 0.0) {
    variance = 0.0;
  }
  stats.luma_mean = static_cast<float>(mean);
  stats.luma_stddev = static_cast<float>(std::sqrt(variance));
  stats.uniform_black =
      stats.luma_mean <= config.max_luma_mean && stats.luma_stddev <= config.max_luma_stddev;
  return stats;
}

CameraOcclusionTracker::CameraOcclusionTracker(CameraOcclusionConfig config)
    : config_(config) {}

void CameraOcclusionTracker::Reset() {
  synthetic_ = false;
  hardware_available_ = false;
  hardware_occluded_ = false;
  hardware_candidate_occluded_ = false;
  hardware_candidate_count_ = 0;
  pixel_occluded_ = false;
  consecutive_black_ = 0;
  last_stats_ = CameraOcclusionStats{};
}

void CameraOcclusionTracker::SetSynthetic(bool synthetic) {
  synthetic_ = synthetic;
  if (synthetic) {
    hardware_available_ = false;
    hardware_occluded_ = false;
    hardware_candidate_occluded_ = false;
    hardware_candidate_count_ = 0;
    pixel_occluded_ = false;
    consecutive_black_ = 0;
  }
}

bool CameraOcclusionTracker::NoteFrame(const FrameBuffer& frame) {
  if (synthetic_) {
    return false;
  }
  last_stats_ = MeasureCameraOcclusion(frame, config_);
  if (last_stats_.uniform_black) {
    ++consecutive_black_;
    if (consecutive_black_ >= config_.consecutive_frames) {
      pixel_occluded_ = true;
    }
  } else {
    consecutive_black_ = 0;
    pixel_occluded_ = false;
  }
  return pixel_occluded_;
}

void CameraOcclusionTracker::NoteHardware(bool available, bool occluded) {
  if (synthetic_) {
    return;
  }
  if (!available) {
    hardware_available_ = false;
    hardware_occluded_ = false;
    hardware_candidate_occluded_ = false;
    hardware_candidate_count_ = 0;
    return;
  }
  const bool next = occluded;
  if (!hardware_available_) {
    // 首次可用：初始状态立即生效，不让用户多等一个去抖窗口。
    hardware_available_ = true;
    hardware_occluded_ = next;
    hardware_candidate_occluded_ = next;
    hardware_candidate_count_ = 0;
    return;
  }
  if (next == hardware_occluded_) {
    hardware_candidate_occluded_ = next;
    hardware_candidate_count_ = 0;
    return;
  }
  if (hardware_candidate_count_ > 0 && next == hardware_candidate_occluded_) {
    ++hardware_candidate_count_;
  } else {
    hardware_candidate_occluded_ = next;
    hardware_candidate_count_ = 1;
  }
  if (hardware_candidate_count_ >= 2) {
    hardware_occluded_ = next;
    hardware_candidate_count_ = 0;
  }
}

}  // namespace media
}  // namespace nycdesk
