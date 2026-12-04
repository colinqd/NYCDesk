// 发送侧的**硬**码率上限：编码器不听话时，由这里把"实际发出去多少字节/秒"钉在目标上。
//
// 为什么需要它（2026-12-04 实测，NYCD-128）：MS 软件 H.264 MFT 的码控属性全部**只存不用**。
// 同一份噪声载荷、1080×608@30、target 8000 kbps 下：
//   * 现状 PeakConstrainedVBR（mean=8000, max=12000）→ 实发 20137 kbps；
//   * 改成 CBR（mode=0, mean=max=8000）        → 实发 20137 kbps（**逐字节相同**）；
//   * 加 AVEncCommonBufferSize / 改 Quality / 设 AVEncVideoMinQP → 同样逐字节相同；
//   * 把码控属性挪到 BEGIN_STREAMING 之前设      → 34343 kbps（更糟）。
// 回读证明属性确实写进了 MFT（mode/max 都读得回来），所以这不是"没设上"，而是这条 MFT
// 在不可压内容上有一个**画质地板**（≈1.06 bit/像素），与 target 无关。
// 结论：`--bitrate` 想真的约束住编码器，唯一可控的落点就是"超预算就不发这一帧"。
//
// 口径（判据是**任意 1 秒窗口**，不是平均值）：
//   窗口内已放行字节 + 本帧估计 ≤ 目标 × 115% / 8（字节/秒）。窗口是**滑动**的，条目 1 秒后过期。
//   为什么用滑动窗口而不是令牌桶：令牌桶的"突发额度"在有大帧（IDR 动辄几百 KB）时会变成
//   免罚通道 —— 实测过两版（桶容量 100ms / 150ms、透支下限 -1s / -桶），1 秒窗口都能冲到
//   目标的 2.3×。滑动窗口没有"额度"这个概念，1 秒的量就是 1 秒的量。
//
// 两个刻意的放宽（都要有理由，别偷偷去掉）：
//   1. 放行用的是**上一帧的实际大小**作估计（真实大小要编完才知道）。估计偏小会让单帧超一点，
//      但下一帧立刻被窗口挡住——误差上界是一帧。
//   2. 单帧比整秒预算还大时，只要窗口是空的就放行：一颗 1080p 的 IDR 在 700 kbps 下就是
//      这种情况，拒绝它等于关键帧永远发不出去（画面再也恢复不了）。窗口非空时仍然拒绝。
//
// 这个类不碰编码器、不碰通道，只回答"这一帧放不放"——所以能在没有编码器的地方被单测钉住。

#ifndef NYCDESK_MEDIA_BITRATE_BUDGET_HPP_
#define NYCDESK_MEDIA_BITRATE_BUDGET_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {

/** 允许的突发比例：任意 1 秒窗口内的实发字节 ≤ 目标 × 115%。任务书的口径，单测钉着。 */
constexpr std::uint32_t kBudgetOvershootPercent = 115;
/** 滑动窗口长度（毫秒）：与"每秒码率"这个产品口径同一时间尺度。 */
constexpr std::uint64_t kBudgetWindowMs = 1000;
/** 窗口里最多记多少帧。30fps 下 1 秒 30 帧；给到 240 是给 240fps/多次编码留的余量。 */
constexpr std::size_t kBudgetWindowEntries = 240;

class BitrateBudget {
 public:
  explicit BitrateBudget(std::uint32_t kbps = 0) noexcept;

  /** 改目标（自适应降/升档时调）。0 = 不限，永远放行。 */
  void SetTargetKbps(std::uint32_t kbps) noexcept;
  std::uint32_t target_kbps() const noexcept { return target_kbps_; }
  /** 允许的上限（kbps）= 目标 × 115%，日志与单测用。 */
  std::uint32_t cap_kbps() const noexcept;
  bool unlimited() const noexcept { return cap_kbps() == 0; }

  /** 这一帧放不放行。`bytes` 是预计要花的字节数（调用方用上一帧的实际大小估）。 */
  bool TryAdmit(std::uint64_t now_ms, std::uint32_t bytes) noexcept;

  /** 编完之后按真实字节数记账。 */
  void Commit(std::uint64_t now_ms, std::uint32_t actual_bytes) noexcept;

  /** 当前窗口里还剩多少字节的额度（可为 0）。日志与单测用。 */
  std::uint64_t available_bytes(std::uint64_t now_ms) noexcept;

 private:
  struct Entry {
    std::uint64_t at_ms{0};
    std::uint32_t bytes{0};
  };

  void Expire(std::uint64_t now_ms) noexcept;
  std::uint64_t cap_bytes_per_window() const noexcept;

  std::uint32_t target_kbps_{0};
  std::uint64_t window_bytes_{0};
  Entry entries_[kBudgetWindowEntries]{};
  std::size_t head_{0};
  std::size_t count_{0};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_BITRATE_BUDGET_HPP_
