#include "nycdesk/media/capture_plan.hpp"

#include <algorithm>

namespace nycdesk {
namespace media {
namespace {

constexpr std::uint64_t kMinAcquireBudgetUs = 15'000;
constexpr std::uint64_t kMaxAcquireBudgetUs = 100'000;
constexpr std::uint32_t kDefaultMaxFps = 30;

bool RectEquals(const OutputRect& candidate, long left, long top, long right, long bottom) noexcept {
  return candidate.left == left && candidate.top == top && candidate.right == right &&
         candidate.bottom == bottom;
}

// 适配器表里 LUID 等于 owner 的那块的枚举序；找不到（表空 / owner 未知 / 表里没有）返回 -1。
int AdapterIndexForLuid(const AdapterRecord* adapters, std::size_t count,
                        std::uint64_t luid) noexcept {
  if (adapters == nullptr || luid == 0) {
    return -1;
  }
  for (std::size_t index = 0; index < count; ++index) {
    if (adapters[index].luid == luid) {
      return adapters[index].index;
    }
  }
  return -1;
}

}  // namespace

AdapterPick PickCaptureAdapter(const OutputRect* outputs, std::size_t output_count,
                               const AdapterRecord* adapters, std::size_t adapter_count, long left,
                               long top, long right, long bottom) noexcept {
  AdapterPick pick;
  if (outputs == nullptr || output_count == 0) {
    return pick;
  }
  AdapterPick verified;
  AdapterPick unverified;
  bool have_verified = false;
  bool have_unverified = false;
  for (std::size_t index = 0; index < output_count; ++index) {
    const OutputRect& candidate = outputs[index];
    if (!RectEquals(candidate, left, top, right, bottom)) {
      continue;
    }
    ++pick.matches;
    const int owner = AdapterIndexForLuid(adapters, adapter_count, candidate.owner_luid);
    if (owner >= 0) {
      if (!have_verified) {
        have_verified = true;
        verified.adapter_index = owner;
        verified.output_index = candidate.output_index;
        verified.reported_adapter_index = candidate.adapter_index;
        verified.owner_verified = true;
      }
    } else if (!have_unverified) {
      have_unverified = true;
      unverified.adapter_index = candidate.adapter_index;
      unverified.output_index = candidate.output_index;
      unverified.reported_adapter_index = candidate.adapter_index;
      unverified.owner_verified = false;
    }
  }
  AdapterPick result = have_verified ? verified : unverified;
  if (!have_verified && !have_unverified) {
    return pick;  // 只有 matches == 0 会走到这里，adapter_index 保持 -1
  }
  result.matches = pick.matches;
  return result;
}

int MatchOutputAdapter(const OutputRect* outputs, std::size_t count, long left, long top, long right,
                       long bottom, unsigned* output_index) noexcept {
  // 传空适配器表 = 只按矩形找、按枚举序取第一条，与这条老契约逐字相同。
  const AdapterPick pick = PickCaptureAdapter(outputs, count, nullptr, 0, left, top, right, bottom);
  if (pick.adapter_index < 0) {
    return -1;
  }
  if (output_index != nullptr) {
    *output_index = pick.output_index;
  }
  return pick.adapter_index;
}

std::uint64_t FrameAcquireBudgetUs(std::uint32_t max_fps) noexcept {
  const std::uint32_t fps = (max_fps == 0) ? kDefaultMaxFps : max_fps;
  const std::uint64_t budget = 1000000ull / fps;
  return std::max(kMinAcquireBudgetUs, std::min(kMaxAcquireBudgetUs, budget));
}

}  // namespace media
}  // namespace nycdesk
