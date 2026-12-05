#include "nycdesk/media/audio_pcm_ring.hpp"

#include <algorithm>

namespace nycdesk {
namespace media {

AudioPcmRing::AudioPcmRing(std::size_t capacity_frames) : capacity_(capacity_frames) {}

void AudioPcmRing::Reset(std::size_t capacity_frames) {
  std::lock_guard<std::mutex> guard(mutex_);
  ring_.clear();
  capacity_ = capacity_frames;
}

void AudioPcmRing::Push(const std::int16_t* samples, std::size_t count) {
  if (samples == nullptr || count == 0) {
    return;
  }
  std::lock_guard<std::mutex> guard(mutex_);
  if (capacity_ == 0) {
    // 没有容量说明这一路还没开（或者刚停）：数据直接丢，并且**不计入**丢弃数 —— 那不是
    // 过载，是"还没人要"。
    return;
  }
  const std::size_t incoming = std::min(count, capacity_);
  const std::size_t keep = count - incoming;
  // 进来的这一批本身就超过容量：丢进来的前部（而不是把环里的全清了），
  // 丢掉的部分也必须计入丢弃数 —— “已经长到不能再长而被切掉”与“没人要”不是一回事。
  dropped_frames_ += static_cast<std::uint64_t>(keep);
  if (ring_.size() + incoming > capacity_) {
    const std::size_t drop = ring_.size() + incoming - capacity_;
    ring_.erase(ring_.begin(), ring_.begin() + static_cast<std::ptrdiff_t>(drop));
    dropped_frames_ += static_cast<std::uint64_t>(drop);
  }
  ring_.insert(ring_.end(), samples + keep, samples + count);
}

bool AudioPcmRing::Take(std::size_t frames, std::vector<std::int16_t>* out) {
  if (out == nullptr || frames == 0) {
    return false;
  }
  std::lock_guard<std::mutex> guard(mutex_);
  if (ring_.size() < frames) {
    return false;
  }
  out->assign(ring_.begin(), ring_.begin() + static_cast<std::ptrdiff_t>(frames));
  ring_.erase(ring_.begin(), ring_.begin() + static_cast<std::ptrdiff_t>(frames));
  return true;
}

std::size_t AudioPcmRing::size() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return ring_.size();
}

std::uint64_t AudioPcmRing::dropped_frames() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return dropped_frames_;
}

}  // namespace media
}  // namespace nycdesk
