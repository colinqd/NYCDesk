// 捕获重探策略实现（纯函数，见头文件里的现场与取舍）。

#include "nycdesk/common/capture_reselect.hpp"

namespace nycdesk {

bool CaptureReselectDue(const CaptureReselectPolicy& policy, std::uint32_t attempts) noexcept {
  return attempts >= policy.attempts_before_reselect;
}

std::vector<CaptureLevel> CaptureReselectOrder(const std::vector<CaptureLevel>& ladder,
                                               CaptureLevel current) {
  std::vector<CaptureLevel> order;
  order.reserve(ladder.size());
  bool current_seen = false;
  for (const CaptureLevel level : ladder) {
    if (level == current) {
      current_seen = true;
      continue;
    }
    order.push_back(level);
  }
  // current 不在阶梯里（锁屏共享的 LockScreen）时不必补 —— 它本来就不该被重试。
  if (current_seen) {
    order.push_back(current);
  }
  return order;
}

}  // namespace nycdesk
