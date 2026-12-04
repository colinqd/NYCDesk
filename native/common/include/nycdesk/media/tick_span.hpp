// 「一拍多久」的分布与判据 —— 纯数据、零平台头，因此能被单测钉住。
//
// 为什么要这个头文件（NYCD-134）：宿主此前唯一的慢拍证据是 `host_slow_tick`，而它的计时
// 区间只有 `session.Pump()`（读 socket + 分发消息）。**所有采集调用都在紧随其后的
// `pump_video()` 里，从来没有被计时过** —— 于是 NYCD-132 实测到的「整个进程停 7–9 秒」
// 只能从「后端名是 wgc」去猜，日志里根本拿不出「这一拍花了多久、花在哪一段」。
//
// 判据（e2e 断言用）：60 秒窗口内 p99 ≤ 100 ms、max ≤ 250 ms。量的是**一整轮会话循环**
// （读、采集、编码、发送全都在一轮里），所以任何一跳无上界的阻塞都会把它顶红 —— 这正是
// 「卡住几秒」这种用户级症状需要的守卫。
//
// 为什么用固定桶而不是存样本排序：会话循环每秒三万拍，60 秒就是两百万个样本。
// 桶的代价是常数内存 + O(桶数)，p99 取「所在桶的上界」，**偏保守**（只会多报，不会少报）——
// 判据宁可早响。

#ifndef NYCDESK_COMMON_MEDIA_TICK_SPAN_HPP_
#define NYCDESK_COMMON_MEDIA_TICK_SPAN_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {

// 单拍时长的判据。默认值就是 e2e 的验收线，改它要同时改 tools/ci/rules.lock.json。
struct TickSpanBudget {
  std::uint32_t p99_us{100'000};
  std::uint64_t max_us{250'000};
};

class TickSpanWindow {
 public:
  // 桶的上界（微秒）：50/100/150/200/250，之后 500 起每档 ×2，一直到 16.38 s，最后一桶是"更大"。
  // 分界点在判据附近（100 ms、250 ms）加密，再往上按 2 倍走 —— 停 200 ms、2 s、8 s 是
  // 三件不同的事，日志里必须分得开（一档到底的话 p99 只能报个"很大"，没法读）。
  static constexpr std::size_t kBuckets = 22;

  void Add(std::uint64_t us) noexcept;
  void Reset() noexcept;

  std::uint64_t count() const noexcept { return count_; }
  std::uint64_t max_us() const noexcept { return max_us_; }
  // 覆盖 pct（0..100）的那个桶的上界；空窗口返回 0。
  std::uint32_t PercentileUs(double pct) const noexcept;
  // 空窗口算「没越界」：没有样本时不该判红。
  bool WithinBudget(const TickSpanBudget& budget) const noexcept {
    return PercentileUs(99.0) <= budget.p99_us && max_us_ <= budget.max_us;
  }

 private:
  std::uint64_t counts_[kBuckets]{};
  std::uint64_t count_{0};
  std::uint64_t max_us_{0};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_COMMON_MEDIA_TICK_SPAN_HPP_
