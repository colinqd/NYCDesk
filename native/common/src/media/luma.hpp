// 降采样检测的像素口径（平台私有头，不进 include/）：BT.601 整数亮度 + 差值绝对值。
//
// 为什么必须一份：frame_change（静止判定）与 text_mask（文字区判定）都在**比较**亮度，
// 绝对值不重要，重要的是同一块像素在两个判据里得到同一个亮度。各写一份权重，某天只改
// 一处，就会让「静止」和「文字区」对同一帧给出相反的结论 —— 而这种偏差在两个单测里
// 各自都还是绿的，因为每个用例只盯着自己那份实现。

#ifndef NYCDESK_COMMON_SRC_MEDIA_LUMA_HPP_
#define NYCDESK_COMMON_SRC_MEDIA_LUMA_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {
namespace detail {

// 整数权重：只用于比较，不引入浮点。black_frame.cpp 也复用这一份，避免两处口径漂移。
inline std::uint32_t LumaFromRgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
  return (77u * r + 150u * g + 29u * b) >> 8;
}

inline std::uint32_t LumaOf(const std::uint8_t* bgra) noexcept {
  return LumaFromRgb(bgra[2], bgra[1], bgra[0]);
}

inline std::uint32_t AbsDiff(std::uint32_t a, std::uint32_t b) noexcept {
  return a > b ? a - b : b - a;
}

}  // namespace detail
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_COMMON_SRC_MEDIA_LUMA_HPP_
