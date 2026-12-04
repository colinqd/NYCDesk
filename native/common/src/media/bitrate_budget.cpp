#include "nycdesk/media/bitrate_budget.hpp"

namespace nycdesk {
namespace media {

BitrateBudget::BitrateBudget(std::uint32_t kbps) noexcept : target_kbps_(kbps) {}

void BitrateBudget::SetTargetKbps(std::uint32_t kbps) noexcept {
  if (kbps == target_kbps_) {
    return;
  }
  // 换目标时把窗口清空：旧目标下已经用掉的额度属于旧目标，结转到新的低目标上会让
  // "降到 700"在链路上晚一拍才看得见（窗口里压着的 8000 级字节仍然合法）。
  target_kbps_ = kbps;
  window_bytes_ = 0;
  head_ = 0;
  count_ = 0;
}

std::uint32_t BitrateBudget::cap_kbps() const noexcept {
  const std::uint64_t capped =
      static_cast<std::uint64_t>(target_kbps_) * kBudgetOvershootPercent / 100u;
  return capped > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(capped);
}

std::uint64_t BitrateBudget::cap_bytes_per_window() const noexcept {
  return static_cast<std::uint64_t>(cap_kbps()) * 1000u / 8u;
}

void BitrateBudget::Expire(std::uint64_t now_ms) noexcept {
  while (count_ > 0) {
    const Entry& oldest = entries_[head_];
    if (now_ms >= oldest.at_ms && now_ms - oldest.at_ms < kBudgetWindowMs) {
      break;
    }
    window_bytes_ -= window_bytes_ >= oldest.bytes ? oldest.bytes : window_bytes_;
    head_ = (head_ + 1) % kBudgetWindowEntries;
    --count_;
  }
}

bool BitrateBudget::TryAdmit(std::uint64_t now_ms, std::uint32_t bytes) noexcept {
  if (unlimited()) {
    return true;
  }
  Expire(now_ms);
  const std::uint64_t cap = cap_bytes_per_window();
  if (window_bytes_ + static_cast<std::uint64_t>(bytes) <= cap) {
    return true;
  }
  // 单帧就比整秒预算还大（低码率下的一颗 IDR）：窗口空着才放行，否则拒绝。
  // 不这么写会让"比一整秒还大"变成一个永远成立的免罚条件。
  return bytes > cap && window_bytes_ == 0;
}

void BitrateBudget::Commit(std::uint64_t now_ms, std::uint32_t actual_bytes) noexcept {
  if (unlimited()) {
    return;
  }
  Expire(now_ms);
  if (count_ == kBudgetWindowEntries) {
    // 环形缓冲满了（>240 帧/秒）：丢掉最旧的一条，宁可少算额度也不许越界写。
    window_bytes_ -= window_bytes_ >= entries_[head_].bytes ? entries_[head_].bytes : window_bytes_;
    head_ = (head_ + 1) % kBudgetWindowEntries;
    --count_;
  }
  const std::size_t tail = (head_ + count_) % kBudgetWindowEntries;
  entries_[tail].at_ms = now_ms;
  entries_[tail].bytes = actual_bytes;
  ++count_;
  window_bytes_ += actual_bytes;
}

std::uint64_t BitrateBudget::available_bytes(std::uint64_t now_ms) noexcept {
  if (unlimited()) {
    return 0xFFFFFFFFFFFFFFFFull;
  }
  Expire(now_ms);
  const std::uint64_t cap = cap_bytes_per_window();
  return window_bytes_ >= cap ? 0 : cap - window_bytes_;
}

}  // namespace media
}  // namespace nycdesk
