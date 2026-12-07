// 时钟实现（唯一需要 <chrono> 的翻译单元，其余代码一律经 Clock 接口取时间）。

#include "nycdesk/common/clock.hpp"

#include <chrono>

namespace nycdesk {
namespace {

using SteadyBase = std::chrono::steady_clock;

std::uint64_t SinceStartUs() noexcept {
  // 静态局部变量保证只有一个起点，且线程安全初始化。
  static const SteadyBase::time_point kStart = SteadyBase::now();
  const auto delta = SteadyBase::now() - kStart;
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(delta).count());
}

using WallBase = std::chrono::system_clock;

std::uint64_t WallSinceEpochUs() noexcept {
  const auto delta = WallBase::now().time_since_epoch();
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(delta).count());
}

}  // namespace

std::uint64_t MonotonicUs() noexcept { return SinceStartUs(); }

std::uint64_t WallUs() noexcept { return WallSinceEpochUs(); }

std::uint64_t SteadyClock::NowUs() const { return SinceStartUs(); }

std::uint64_t SteadyNowMs() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(SteadyBase::now().time_since_epoch())
          .count());
}

}  // namespace nycdesk
