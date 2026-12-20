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
  for (const CaptureLevel level : ladder) {
    if (level != current) {
      order.push_back(level);
    }
  }
  return order;
}

}  // namespace nycdesk
