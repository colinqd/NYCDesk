// FaultBackoff 实现：阈值 + 指数退避两条判据，别的什么都不做。

#include "nycdesk/common/fault_backoff.hpp"

namespace nycdesk {
namespace {

std::uint32_t NextDelayMs(const FaultBackoffPolicy& policy, std::uint32_t current) noexcept {
  const std::uint32_t doubled = current > policy.max_retry_ms / 2u ? policy.max_retry_ms : current * 2u;
  return doubled > policy.max_retry_ms ? policy.max_retry_ms : doubled;
}

}  // namespace

FaultBackoff::FaultBackoff(FaultBackoffPolicy policy, Clock& clock)
    : policy_(policy), clock_(clock), delay_ms_(policy.first_retry_ms) {}

bool FaultBackoff::NoteFault() {
  if (faults_ != 0xFFFFFFFFu) {
    ++faults_;
  }
  if (faults_ < policy_.faults_before_retry) {
    return false;  // 还没到阈值：不付重建的代价
  }
  if (!DueNow()) {
    return false;  // 窗口内：不重复 Initialize
  }
  if (attempts_ != 0xFFFFFFFFu) {
    ++attempts_;
  }
  // 本次尝试之后要等 delay_ms_ 才允许下一发；然后窗口翻倍（封顶 max_retry_ms）。
  // 只有 NoteHealthy 能把窗口缩回去 —— 否则「一直坏着」的会话会永远停在最短间隔上重试。
  next_attempt_us_ = clock_.NowUs() + static_cast<std::uint64_t>(delay_ms_) * 1000u;
  delay_ms_ = NextDelayMs(policy_, delay_ms_);
  has_attempt_ = true;
  return true;
}

bool FaultBackoff::DueNow() const {
  if (!has_attempt_) {
    return true;  // 还没尝试过：阈值一到就动手
  }
  return clock_.NowUs() >= next_attempt_us_;
}

void FaultBackoff::NoteHealthy() {
  faults_ = 0;
  attempts_ = 0;
  delay_ms_ = policy_.first_retry_ms;
  next_attempt_us_ = 0;
  has_attempt_ = false;
}

}  // namespace nycdesk
