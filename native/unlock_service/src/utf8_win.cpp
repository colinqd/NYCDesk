// UTF-8 ⇄ UTF-16 转换（平台层的唯一一份）。
//
// 为什么单独一个 TU：安装落地的目录链用例要在单测二进制里跑（它必须真的在磁盘上建出
// 缺失的祖父目录），而 install_win.cpp 只依赖这两个转换；把 Narrow/Widen 留在 pipe_win.cpp
// 里，为了跑一条建目录用例就得把整条命名管道链路链进单测。
// 转换只做「按 UTF-8 严格对应」这一件事：失败就是空串，不猜、不截断。

#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <string>

namespace nycdesk {
namespace unlock {

std::string Narrow(const std::wstring& wide) {
  if (wide.empty()) {
    return std::string();
  }
  const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return std::string();
  }
  std::string out(static_cast<std::size_t>(size), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), size,
                        nullptr, nullptr);
  return out;
}

std::wstring Widen(const std::string& utf8) {
  if (utf8.empty()) {
    return std::wstring();
  }
  const int size = ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  if (size <= 0) {
    return std::wstring();
  }
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), size);
  return out;
}

}  // namespace unlock
}  // namespace nycdesk
