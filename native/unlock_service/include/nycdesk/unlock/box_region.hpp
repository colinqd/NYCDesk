// 口令框区域的像素判据（纯逻辑）。
//
// 为什么单独抽出来：DirectUI 自绘的框对某条注入通道可能完全不响应，而「没响应」与
// 「响应了但口令错」在日志里长得一样。打字前后各采一帧、只比口令框那一块 —— 变了才算
// 字符真的进去了。阈值取 150 像素：光标闪烁一次约 2×16=32 像素，一个圆点约 30 像素，
// 口令通常 6 个字符以上，所以「只有光标在闪」不会被判成「字符进去了」。
// 抽到纯逻辑层是为了让这条判据能在 MinGW 单测里钉住，不用真机锁屏。

#ifndef NYCDESK_UNLOCK_BOX_REGION_HPP_
#define NYCDESK_UNLOCK_BOX_REGION_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {
namespace unlock {

// 与 Win32 RECT 同形（left/top/right/bottom），但不依赖 windows.h。
struct PixelBox {
  int left{0};
  int top{0};
  int right{0};
  int bottom{0};
};

inline bool BoxRegionChanged(const std::vector<std::uint32_t>& before,
                             const std::vector<std::uint32_t>& after, const PixelBox& box,
                             std::uint32_t width, std::uint32_t height, int* changed_pixels) {
  if (changed_pixels != nullptr) {
    *changed_pixels = 0;
  }
  if (before.size() != after.size() || width == 0 || height == 0) {
    return false;
  }
  const int left = box.left < 0 ? 0 : box.left;
  const int top = box.top < 0 ? 0 : box.top;
  const int right = box.right > static_cast<int>(width) ? static_cast<int>(width) : box.right;
  const int bottom = box.bottom > static_cast<int>(height) ? static_cast<int>(height) : box.bottom;
  if (right <= left || bottom <= top) {
    return false;
  }
  int changed = 0;
  for (int y = top; y < bottom; ++y) {
    const std::size_t row = static_cast<std::size_t>(y) * width;
    for (int x = left; x < right; ++x) {
      if (before[row + static_cast<std::size_t>(x)] != after[row + static_cast<std::size_t>(x)]) {
        ++changed;
      }
    }
  }
  if (changed_pixels != nullptr) {
    *changed_pixels = changed;
  }
  return changed >= 150;
}

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_BOX_REGION_HPP_
