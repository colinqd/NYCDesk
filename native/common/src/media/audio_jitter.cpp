// 主控端播放侧的抖动缓冲实现（口径移植自 Android AudioJitterBuffer，差异见头注释）。

#include "nycdesk/media/audio_jitter.hpp"

#include <algorithm>
#include <cstring>

namespace nycdesk {
namespace media {
namespace {
// 一帧至少 1 ms，避免 duration_ms=0 的坏帧把水位算成 0（那会让缓冲一直"够不着目标"）。
// count 是 int16 样本数（交错）：算毫秒前先除以声道数换成帧数。
std::uint16_t EffectiveMs(std::uint16_t duration_ms, std::size_t count, std::uint32_t rate,
                          std::uint8_t channels) {
  if (duration_ms > 0) {
    return duration_ms;
  }
  if (rate == 0) {
    return 1;
  }
  const std::size_t frames = count / (channels == 0 ? 1 : channels);
  const std::uint32_t ms = static_cast<std::uint32_t>(frames * 1000u / rate);
  if (ms == 0) {
    return 1;
  }
  return static_cast<std::uint16_t>(ms > 65535u ? 65535u : ms);
}

// 饱和加法：对端可控的 gap 可能极大，计数回绕会让诊断看起来「没补过静音」。
std::uint64_t SaturatingAdd(std::uint64_t a, std::uint64_t b) {
  return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}
}  // namespace

AudioJitterBuffer::AudioJitterBuffer(std::uint32_t sample_rate, std::uint32_t target_ms,
                                     std::uint32_t min_ms, std::uint32_t max_ms,
                                     std::uint8_t channels)
    : sample_rate_(sample_rate == 0 ? 48000u : sample_rate),
      channels_(channels == 0 ? 1 : channels),
      target_ms_(target_ms),
      min_ms_(min_ms),
      max_ms_(max_ms == 0 ? target_ms : max_ms) {}

void AudioJitterBuffer::Configure(std::uint32_t sample_rate, std::uint8_t channels) {
  std::lock_guard<std::mutex> lock(mutex_);
  sample_rate_ = sample_rate == 0 ? 48000u : sample_rate;
  channels_ = channels == 0 ? 1 : channels;
  queue_.clear();
  started_ = false;
  expected_ = -1;
  stats_ = AudioJitterStats{};
}

std::size_t AudioJitterBuffer::buffered_samples_locked() const {
  std::size_t total = 0;
  for (const Entry& entry : queue_) {
    total += entry.samples.size() - entry.offset;
  }
  return total;
}

std::uint32_t AudioJitterBuffer::buffered_ms_locked() const {
  if (sample_rate_ == 0) {
    return 0;
  }
  const std::size_t frames = buffered_samples_locked() / (channels_ == 0 ? 1 : channels_);
  return static_cast<std::uint32_t>(frames * 1000u / sample_rate_);
}

void AudioJitterBuffer::append_locked(const std::int16_t* samples, std::size_t count,
                                      std::uint16_t duration_ms) {
  Entry entry;
  entry.samples.assign(samples, samples + count);
  entry.duration_ms = duration_ms;
  queue_.push_back(std::move(entry));
}

void AudioJitterBuffer::drop_oldest_until_below_max_locked() {
  // 链路变慢时丢最旧的、把延迟拉回目标；**不丢新帧** —— 旧音频已经过时，
  // 丢新帧等于让声音永远停在过去某一刻。
  while (buffered_ms_locked() > max_ms_ && queue_.size() > 1) {
    queue_.pop_front();
    ++stats_.overflow_dropped;
  }
}

bool AudioJitterBuffer::Push(std::uint64_t seq, const std::int16_t* samples, std::size_t count,
                             std::uint16_t duration_ms) {
  if (samples == nullptr || count == 0) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto frame_seq = static_cast<std::int64_t>(seq);
  if (expected_ >= 0 && frame_seq < expected_) {
    // 迟到帧：它该播的位置已经播过了。塞回去只会让后面的帧整体错位。
    ++stats_.late_dropped;
    return false;
  }
  if (expected_ < 0) {
    expected_ = frame_seq;
  }
  if (frame_seq > expected_) {
    const std::uint64_t gap = static_cast<std::uint64_t>(frame_seq - expected_);
    const std::uint16_t frame_ms = EffectiveMs(duration_ms, count, sample_rate_, channels_);
    // 对端序号跳变可以任意大（frame_id 是 uint32，一帧 4e9 就能让逐帧补静音变成
    // 数十亿次分配并一直持锁）。空洞比整个缓冲上限还长时不可能是「短暂丢包」——
    // 直接重锚 expected_，不补静音。
    const bool gap_exceeds_buffer = gap > static_cast<std::uint64_t>(max_ms_) / frame_ms;
    if (!gap_exceeds_buffer && buffered_ms_locked() < min_ms_) {
      // 水位不足：缺口必须用静音补上，否则播放会提前（音调抖动）或直接欠载。
      // 只补到 min_ms_ 水位：多补的静音只会被 drop_oldest 丢掉，还会把延迟推高。
      std::vector<std::int16_t> silence(count, 0);
      std::uint64_t filled = 0;
      while (filled < gap && buffered_ms_locked() < min_ms_) {
        append_locked(silence.data(), silence.size(), frame_ms);
        ++stats_.gap_silence_frames;
        ++filled;
      }
      stats_.silence_samples = SaturatingAdd(stats_.silence_samples, filled * count);
      stats_.gaps_skipped += gap - filled;
    } else {
      // 水位还够（或空洞超过缓冲上限）：直接跳过缺口，不为一个几十毫秒的洞再插一段静音。
      stats_.gaps_skipped += gap;
    }
  }
  append_locked(samples, count, EffectiveMs(duration_ms, count, sample_rate_, channels_));
  expected_ = frame_seq + 1;
  drop_oldest_until_below_max_locked();
  stats_.jitter_ms = buffered_ms_locked();
  return true;
}

std::size_t AudioJitterBuffer::Pull(std::int16_t* out, std::size_t frames) {
  if (out == nullptr || frames == 0) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!started_) {
    // 启动前先攒到目标水位。攒不够就给整块静音：WASAPI 必须被喂满，
    // 而"少写"会让引擎产生一次真实的欠载噪声。
    if (buffered_ms_locked() < target_ms_ || queue_.empty()) {
      std::memset(out, 0, frames * sizeof(std::int16_t));
      stats_.silence_samples = SaturatingAdd(stats_.silence_samples, frames);
      stats_.jitter_ms = buffered_ms_locked();
      return 0;
    }
    started_ = true;
  }
  std::size_t written = 0;
  while (written < frames && !queue_.empty()) {
    Entry& front = queue_.front();
    const std::size_t available = front.samples.size() - front.offset;
    const std::size_t take = std::min(available, frames - written);
    std::memcpy(out + written, front.samples.data() + front.offset, take * sizeof(std::int16_t));
    written += take;
    front.offset += take;
    if (front.offset >= front.samples.size()) {
      queue_.pop_front();
    }
  }
  if (written < frames) {
    // 欠载：这一块剩下的补静音，但**不把下一帧提前**（它还没到就是还没到）。
    std::memset(out + written, 0, (frames - written) * sizeof(std::int16_t));
    stats_.silence_samples = SaturatingAdd(stats_.silence_samples, frames - written);
  }
  stats_.jitter_ms = buffered_ms_locked();
  return written;
}

void AudioJitterBuffer::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.clear();
  started_ = false;
  expected_ = -1;
  stats_ = AudioJitterStats{};
}

bool AudioJitterBuffer::playing() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return started_;
}

AudioJitterStats AudioJitterBuffer::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

}  // namespace media
}  // namespace nycdesk
