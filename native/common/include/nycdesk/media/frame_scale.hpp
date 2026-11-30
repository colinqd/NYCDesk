// 降规格（--max-width / --scale）的尺寸决策。
//
// 为什么尺寸数学在 common 而不在平台层：平台层只该认识 OS 调用（Windows 的 StretchBlt），
// 「缩不缩、缩到多大、缩完编码器会不会不认」是会话策略，两个平台必须得出同一个答案。
// 这也是 2026-11-30 那次「手机只拿到 192 kbps、1080p 关键帧拼不起来」的根治点：
// 链路带宽是外部事实，被控端唯一能做的就是**少发点像素**。
//
// 三条硬约束写在这里，平台层不需要重复判断：
//   * 宽高必须是**偶数**：H.264 的 4:2:0 色度按 2x2 采样，奇数边长要么被编码器拒绝，
//     要么在右/下边缘产生一条错的色带；
//   * 目标**不小于**源尺寸时返回 false：放大会让码率更高、画质更差，没有场景需要它；
//   * 有下限（kMinScaleDimension）：缩到 16px 宽的画面在手机上没有任何可用性，
//     而 0 宽会让编码器进入未定义行为。

#ifndef NYCDESK_MEDIA_FRAME_SCALE_HPP_
#define NYCDESK_MEDIA_FRAME_SCALE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/** 缩放请求：两个来源二选一（CLI 层已保证互斥）。两者都为 0 = 不缩放。 */
struct ScaleRequest {
  /** 只缩宽度到这么大，高度等比。0 = 不用这一条。 */
  std::uint32_t max_width{0};
  /** 等比缩放系数 0.25..1.0。0 = 不用这一条。 */
  double factor{0.0};

  bool requested() const { return max_width > 0 || factor > 0.0; }
};

/** 缩放允许的下限（宽或高）：再小就不是「降规格」，是「没画面」。 */
inline constexpr std::uint32_t kMinScaleDimension = 16;
/** 允许的最小倍率。比这更小的倍率应当用 max_width 表达，而不是一个没人算得清的百分比。 */
inline constexpr double kMinScaleFactor = 0.25;
inline constexpr double kMaxScaleFactor = 1.0;

/**
 * 算出目标尺寸。返回 false = 不该缩（没请求 / 参数非法 / 目标不小于源）。
 *
 * out_width/out_height 只在返回 true 时被写；调用方不必先清零。
 */
bool ComputeScaledSize(std::uint32_t width, std::uint32_t height, const ScaleRequest& request,
                       std::uint32_t* out_width, std::uint32_t* out_height);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FRAME_SCALE_HPP_
