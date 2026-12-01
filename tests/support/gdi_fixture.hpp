// Win32 测试共用的 GDI 位图夹具。
//
// 为什么要有这一份：光标图标（cursor_capture_test）与遮罩截图（session_control_test）
// 各自手填了同样 7 个 BITMAPINFOHEADER 字段。这种重复最坏的地方不是多几行，而是
// **填错了测试照样绿**——比如 biHeight 忘了取负，像素上下颠倒，均值断言仍然过。
// 集中一处之后只剩一种写法，错的写法无处可抄。
//
// 纪律：只放夹具，不认识被测对象，也不含任何产品逻辑。

#ifndef NYCDESK_TESTS_SUPPORT_GDI_FIXTURE_HPP_
#define NYCDESK_TESTS_SUPPORT_GDI_FIXTURE_HPP_

#include <windows.h>

namespace nycdesk {
namespace test_support {

// 32bpp、自上而下（biHeight 取负）的 BGRA DIB 描述：调用方按 width*height*4 分配缓冲。
inline BITMAPINFO TopDownBgraInfo(int width, int height) {
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  return info;
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_GDI_FIXTURE_HPP_
