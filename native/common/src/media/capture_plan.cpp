#include "nycdesk/media/capture_plan.hpp"

#include <algorithm>

namespace nycdesk {
namespace media {
namespace {

constexpr std::uint64_t kMinAcquireBudgetUs = 15'000;
constexpr std::uint64_t kMaxAcquireBudgetUs = 100'000;
constexpr std::uint32_t kDefaultMaxFps = 30;

}  // namespace

int MatchOutputAdapter(const OutputRect* outputs, std::size_t count, long left, long top, long right,
                       long bottom, unsigned* output_index) noexcept {
  if (outputs == nullptr) {
    return -1;
  }
  for (std::size_t index = 0; index < count; ++index) {
    const OutputRect& candidate = outputs[index];
    if (candidate.left != left || candidate.top != top || candidate.right != right ||
        candidate.bottom != bottom) {
      continue;
    }
    if (output_index != nullptr) {
      *output_index = candidate.output_index;
    }
    return candidate.adapter_index;
  }
  return -1;
}

std::uint64_t FrameAcquireBudgetUs(std::uint32_t max_fps) noexcept {
  const std::uint32_t fps = (max_fps == 0) ? kDefaultMaxFps : max_fps;
  const std::uint64_t budget = 1000000ull / fps;
  return std::max(kMinAcquireBudgetUs, std::min(kMaxAcquireBudgetUs, budget));
}

}  // namespace media
}  // namespace nycdesk
