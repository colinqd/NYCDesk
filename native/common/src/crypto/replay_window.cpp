// 64 位滑动窗口重放防护实现。
//
// bitmap_ 的第 0 位对应 highest_，第 k 位对应 highest_ - k。
// 序号是 uint64：比较用减法而不是加法，避免 highest_ + 1 回绕。

#include "nycdesk/crypto/replay_window.hpp"

namespace nycdesk {
namespace crypto {

bool ReplayWindow::Accept(std::uint64_t seq) {
  if (!initialized_) {
    initialized_ = true;
    highest_ = seq;
    bitmap_ = 1;
    ++accepted_;
    return true;
  }

  if (seq > highest_) {
    const std::uint64_t distance = seq - highest_;
    if (distance >= kWindowBits) {
      bitmap_ = 1;
    } else {
      bitmap_ = (bitmap_ << distance) | 1;
    }
    highest_ = seq;
    ++accepted_;
    return true;
  }

  const std::uint64_t distance = highest_ - seq;
  if (distance >= kWindowBits) {
    ++too_old_;
    return false;
  }
  const std::uint64_t mask = static_cast<std::uint64_t>(1) << distance;
  if ((bitmap_ & mask) != 0) {
    ++duplicates_;
    return false;
  }
  bitmap_ |= mask;
  ++accepted_;
  return true;
}

void ReplayWindow::Reset() {
  initialized_ = false;
  highest_ = 0;
  bitmap_ = 0;
  accepted_ = 0;
  duplicates_ = 0;
  too_old_ = 0;
}

}  // namespace crypto
}  // namespace nycdesk
