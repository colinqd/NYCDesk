#include "nycdesk/media/audio_encoder.hpp"

namespace nycdesk {
namespace media {
namespace {

// ASC 在 MF_MT_USER_DATA 里只占最后两字节（AAC-LC，48 kHz，单声道）。
constexpr std::size_t kAacAscBytes = 2;
// ASC 首字节高 5 位是 audioObjectType：2 = AAC-LC。
constexpr std::uint8_t kAacObjectTypeLc = 2;

}  // namespace

void AacPcmFramer::Reset() {
  pending_.clear();
  base_pts_us_ = 0;
  has_base_ = false;
}

void AacPcmFramer::Push(const std::int16_t* samples, std::uint32_t frames, std::uint64_t pts_us,
                        std::uint32_t sample_rate) {
  if (samples == nullptr || frames == 0) {
    return;
  }
  sample_rate_ = sample_rate == 0 ? kAudioSampleRate : sample_rate;
  if (!has_base_) {
    // 第一个样本的时间：后面每一帧都按"上一帧起点 + 帧长"推，不再依赖调用方给的时间，
    // 这样 10 ms 块的毫秒取整误差不会一帧一帧累积成可听出来的错位。
    base_pts_us_ = pts_us;
    has_base_ = true;
  }
  pending_.insert(pending_.end(), samples, samples + frames);
}

bool AacPcmFramer::TakeFrame(std::vector<std::int16_t>* out, std::uint64_t* out_pts_us) {
  if (out == nullptr || pending_.size() < kAacFrameSamples) {
    return false;
  }
  out->assign(pending_.begin(), pending_.begin() + kAacFrameSamples);
  pending_.erase(pending_.begin(), pending_.begin() + kAacFrameSamples);
  if (out_pts_us != nullptr) {
    *out_pts_us = base_pts_us_;
  }
  base_pts_us_ += static_cast<std::uint64_t>(kAacFrameSamples) * 1000000ull / sample_rate_;
  if (pending_.empty()) {
    has_base_ = false;
  }
  return true;
}

bool ParseAacLcAsc(const std::uint8_t* blob, std::size_t size, std::vector<std::uint8_t>* out) {
  if (blob == nullptr || out == nullptr || size < kAacAscBytes) {
    return false;
  }
  const std::uint8_t* asc = blob + (size - kAacAscBytes);
  if ((asc[0] >> 3) != kAacObjectTypeLc) {
    return false;
  }
  out->assign(asc, asc + kAacAscBytes);
  return true;
}

}  // namespace media
}  // namespace nycdesk
