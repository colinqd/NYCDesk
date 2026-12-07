// NYCDesk common 时钟抽象。
//
// 为什么不用 std::chrono 直接写死：回退阶梯要判「1.5s 内不重复切换」、帧重组要判
// 「120ms 未收齐即超时」。这些逻辑必须能用 FakeClock **确定性**地测（不 sleep、不 flaky），
// 因此所有需要时间的类都接收 `Clock&`，生产传 SteadyClock，测试传 FakeClock。

#ifndef NYCDESK_COMMON_CLOCK_HPP_
#define NYCDESK_COMMON_CLOCK_HPP_

#include <cstdint>

namespace nycdesk {

// 单调微秒计时（进程内单调，不随系统改时间回退）。
std::uint64_t MonotonicUs() noexcept;

// 墙钟微秒（epoch 1970）。**只用于跨进程对时间轴**，进程内判定一律用 MonotonicUs。
//
// 为什么需要它：端到端复现里宿主与主控端是同一台机器上的两个进程，而"反馈样本在哪一段被堵"
// 只能靠三条日志的时刻表对齐 —— 两个进程的 MonotonicUs 各有各的原点，减出来的差是垃圾。
// 墙钟会因校时跳变，所以它不许进任何超时/退避/窗口判定（那些全部有 FakeClock 单测钉着）。
std::uint64_t WallUs() noexcept;

// 单调时钟毫秒（time_since_epoch 口径）。心跳监护、重连退避这类「只比差值」的判定用它。
//
// 为什么是它而不是 MonotonicUs()/1000：MonotonicUs 的原点是进程启动，同一份日志里
// 进程 A 的 12000ms 与进程 B 的 3000ms 无法直接比；而这里的口径跨进程可比，
// 差值又与原点无关。两个壳（宿主、主控端）各写一份 duration_cast 是 NYCD-95 的来源：
// 一处用 system_clock 就表现成「刚连上就判超时」。
std::uint64_t SteadyNowMs() noexcept;

class Clock {
 public:
  virtual ~Clock() = default;
  virtual std::uint64_t NowUs() const = 0;
};

// 生产实现。
class SteadyClock final : public Clock {
 public:
  std::uint64_t NowUs() const override;
};

// 测试实现：时间完全由测试推进。
class FakeClock final : public Clock {
 public:
  explicit FakeClock(std::uint64_t start_us = 0) noexcept : now_us_(start_us) {}
  std::uint64_t NowUs() const override { return now_us_; }
  void AdvanceUs(std::uint64_t delta_us) noexcept { now_us_ += delta_us; }
  void AdvanceMs(std::uint64_t delta_ms) noexcept { now_us_ += delta_ms * 1000u; }
  void SetUs(std::uint64_t now_us) noexcept { now_us_ = now_us; }

 private:
  std::uint64_t now_us_;
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_CLOCK_HPP_
