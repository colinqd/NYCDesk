// 一帧的亮度均值与标准差（纯逻辑，子采样 4096 点）。
//
// 为什么不能只看均值：锁屏本身就是暗的 —— `luma=15.9` 在「能看到密码框」和「全黑」
// 两种情况下都出现过（2026-12-22 12:15 好、12:2x 坏，同一个值）。而全黑帧的标准差
// 接近 0，真实锁屏有头像、文字、按钮，标准差明显大于 0。
// 抽到纯逻辑层是为了让「全黑帧判据」能在 MinGW 单测里钉住，不用真机锁屏。

#ifndef NYCDESK_UNLOCK_FRAME_STATS_HPP_
#define NYCDESK_UNLOCK_FRAME_STATS_HPP_

#include <cstdint>

#include "nycdesk/unlock/secure_capture.hpp"

namespace nycdesk {
namespace unlock {

struct FrameStats {
  double mean{0.0};
  double spread{0.0};
};

// 首帧日志要的「均值 + 标准差」一次取齐：直接复用 secure_capture 的判据函数（同一套 4096 点
// 抽样口径）。不再各写一份循环 —— 两份循环一旦分叉（步长/公式），日志里的 spread 与
// 「这一帧能不能当基线」用的就不是同一个数。
inline FrameStats MeasureFrameStats(const std::uint32_t* pixels, std::uint32_t width,
                                    std::uint32_t height) {
  FrameStats stats;
  stats.mean = MeasureFrameLuma(pixels, width, height, 4096);
  stats.spread = MeasureFrameSpread(pixels, width, height, 4096);
  return stats;
}

// 全黑帧判据只在**普通桌面**上生效：安全桌面上 BitBlt 必然全黑，那是采集路径的固有属性，
// 不是故障（NYCD-352 F-10 从 lock_helper_win.cpp 抽出）。
inline bool IsBlackFrameFailure(double spread, bool secure_desktop, double threshold) noexcept {
  return !secure_desktop && spread < threshold;
}

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_FRAME_STATS_HPP_
