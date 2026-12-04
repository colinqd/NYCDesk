#include "nycdesk/media/tick_span.hpp"

namespace nycdesk {
namespace media {
namespace {

// 每桶上界（微秒）。最后一桶是「比上一桶更大的一切」。
constexpr std::uint32_t kBucketUpperUs[TickSpanWindow::kBuckets] = {
    50,       100,      150,      200,      250,       500,       1000,      2000,
    4000,     8000,     16000,    32000,    64000,     128000,    256000,    512000,
    1024000,  2048000,  4096000,  8192000,  16384000,  0xFFFFFFFFu};

std::size_t BucketFor(std::uint64_t us) noexcept {
  for (std::size_t index = 0; index < TickSpanWindow::kBuckets; ++index) {
    if (us <= kBucketUpperUs[index]) {
      return index;
    }
  }
  return TickSpanWindow::kBuckets - 1;
}

}  // namespace

void TickSpanWindow::Add(std::uint64_t us) noexcept {
  ++counts_[BucketFor(us)];
  ++count_;
  if (us > max_us_) {
    max_us_ = us;
  }
}

void TickSpanWindow::Reset() noexcept {
  for (std::size_t index = 0; index < kBuckets; ++index) {
    counts_[index] = 0;
  }
  count_ = 0;
  max_us_ = 0;
}

std::uint32_t TickSpanWindow::PercentileUs(double pct) const noexcept {
  if (count_ == 0) {
    return 0;
  }
  if (pct <= 0.0) {
    return kBucketUpperUs[0];
  }
  // 需要覆盖的样本数：ceil(count * pct / 100)。用整数算，免得 0.99 的浮点乘法在
  // 大样本上算出"差一个"的边界（判据的边界值必须有确定答案）。
  const std::uint64_t scaled = static_cast<std::uint64_t>(pct * 100.0 + 0.5);
  std::uint64_t need = (count_ * scaled + 9999ull) / 10000ull;
  if (need == 0) {
    need = 1;
  }
  std::uint64_t cumulative = 0;
  for (std::size_t index = 0; index < kBuckets; ++index) {
    cumulative += counts_[index];
    if (cumulative >= need) {
      return kBucketUpperUs[index];
    }
  }
  return kBucketUpperUs[kBuckets - 1];
}

}  // namespace media
}  // namespace nycdesk
