// native/win_media 的 UTF-8 ↔ UTF-16 转换：只有 Win32 调用，没有业务判断。
//
// 为什么单独一个头，而不是塞进 win_internal.hpp：那个头会把 d3d11 / dxgi / WGC 一起拖进来，
// 而宿主单实例、设备身份这两个非媒体文件（以及 tests/native 的夹具）只需要转一次字符串。
// 各写一份的后果不是难看，而是失败语义各不相同 —— 少分配一个字节就让 WideCharToMultiByte
// 直接失败、名字变空串（win_internal.hpp 里同名函数的注释记着这件事）。
//
// 严格口径：坏字节序列返回空串，不静默替换成 '?'。'?' 一旦进了路径或身份名，故障会出现在
// 「文件找不到」「身份对不上」这些离转换很远的地方。

#ifndef NYCDESK_WIN_MEDIA_WIN_TEXT_HPP_
#define NYCDESK_WIN_MEDIA_WIN_TEXT_HPP_

#if !defined(_WIN32)
#error "native/win_media 只能在 Windows 上编译"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace nycdesk {
namespace win {

// UTF-16 → UTF-8。空串进空串出。
inline std::string Utf8FromWide(std::wstring_view wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int length = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string utf8(static_cast<std::size_t>(length), '\0');
  if (::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(),
                            length, nullptr, nullptr) != length) {
    return std::string();
  }
  return utf8;
}

// UTF-8 → UTF-16。MB_ERR_INVALID_CHARS：坏字节序列返回空串而不是替换成 U+FFFD。
// 长度上限 32767 是 Win32 单次转换的整数上限，超过它 MultiByteToWideChar 本来也会失败。
inline std::wstring WideFromUtf8(std::string_view utf8) {
  if (utf8.empty() || utf8.size() > 32767) {
    return std::wstring();
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
  if (length <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<std::size_t>(length), L'\0');
  if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), wide.data(), length) != length) {
    return std::wstring();
  }
  return wide;
}

}  // namespace win
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_WIN_TEXT_HPP_
