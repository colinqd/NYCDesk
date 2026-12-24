// 服务内部平台代码的共用小工具（**不是**对外接口，只在 src/ 内被两个 TU 用）。
//
// 为什么要有这个头：`Win32Text` 原先在 inject_win.cpp 与 helper_win.cpp 各有一份完全
// 相同的实现 —— 同一段「把 GetLastError 翻成一句人话」的代码有两份，改一处漏一处就会
// 出现「同一个错误在两条路径上文案不同」，而这正是排障时最容易把人带偏的那类不一致。
// 门禁（tools/ci/dupcheck.py）也会把它算成重复代码。

#ifndef NYCDESK_UNLOCK_WIN_DETAIL_HPP_
#define NYCDESK_UNLOCK_WIN_DETAIL_HPP_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/unlock/platform.hpp"

namespace nycdesk {
namespace unlock {
namespace detail {

// COM 指针的最小 RAII：MinGW 与 MSVC 都能编，不引入 WRL。
// 为什么放这里：desktop_dup_win 与 session_lock_win 各写过一份逐字相同的模板，
// 改一处漏一处就会在另一条路径上漏 Release（COM 泄漏）。
template <typename T>
struct ComPtr {
  T* value{nullptr};
  ~ComPtr() {
    if (value != nullptr) {
      value->Release();
    }
  }
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  T** out() { return &value; }
  void Reset() {
    if (value != nullptr) {
      value->Release();
      value = nullptr;
    }
  }
};

// 严格 UTF-8 → UTF-16：非法字节返回 false，**不猜、不截断**。
//
// helper_win 的口令注入与 lock_screen_host 的文本注入各写过一遍同一段「两次
// MultiByteToWideChar」；两处的失败后果不同（拒绝注入 / 拒绝这条输入），但转换本身只有一份。
inline bool Utf8ToWide(std::string_view utf8, std::vector<wchar_t>* out) {
  if (out == nullptr) {
    return false;
  }
  out->clear();
  if (utf8.empty()) {
    return true;
  }
  const int units = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), nullptr, 0);
  if (units <= 0) {
    return false;
  }
  out->assign(static_cast<std::size_t>(units), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                        out->data(), units);
  return true;
}

// 桌面句柄的名字（GetUserObjectInformation(UOI_NAME)）。空 = 读不到。
// 两个助手各写过一份（一份 UTF-8 转换、一份 ASCII 折叠）；桌面名只有 Default/Winlogon
// 这类 ASCII，收敛到一处（NYCD-352 F-10）。
inline std::string DesktopNameOf(HANDLE desktop) {
  if (desktop == nullptr) {
    return std::string();
  }
  wchar_t buffer[128] = L"";
  DWORD needed = 0;
  if (::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed) == FALSE) {
    return std::string();
  }
  std::string name;
  for (const wchar_t* p = buffer; *p != 0; ++p) {
    name.push_back(*p < 128 ? static_cast<char>(*p) : '?');
  }
  return name;
}

// 「<做什么>（win32=<码>）<系统消息>」。系统消息由 FormatMessage 给，末尾的换行与空格去掉。
inline std::string Win32Text(const char* what, DWORD code) {
  wchar_t buffer[192] = L"";
  ::FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                   buffer, 192, nullptr);
  std::string text = Narrow(buffer);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
    text.pop_back();
  }
  char head[96];
  std::snprintf(head, sizeof(head), "%s (win32=%lu) ", what, static_cast<unsigned long>(code));
  return std::string(head) + text;
}

}  // namespace detail
}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_WIN_DETAIL_HPP_
