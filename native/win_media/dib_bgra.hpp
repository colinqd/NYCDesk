// 32bpp top-down BGRA 的 BITMAPINFO 表头：GDI 捕获、系统光标读取、降规格缩放三处共用一份。
//
// 为什么要抽出来：这三个地方都必须写「biHeight 取负数」，而负高度就是"行 0 是屏幕最上面
// 那一行"的全部约定。写漏一处不会报错 —— 得到的是上下颠倒的画面，而且在缩略图上更难看出
// 是哪一层翻的。约定只留一份，改的时候才不会漏。

#ifndef NYCDESK_WIN_MEDIA_DIB_BGRA_HPP_
#define NYCDESK_WIN_MEDIA_DIB_BGRA_HPP_

#include <cstdint>

#include <windows.h>

namespace nycdesk {
namespace media {

inline BITMAPINFO TopDownBgraInfo(std::uint32_t width, std::uint32_t height) {
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = static_cast<LONG>(width);
  info.bmiHeader.biHeight = -static_cast<LONG>(height);   // 负数 = top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  return info;
}

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_DIB_BGRA_HPP_
