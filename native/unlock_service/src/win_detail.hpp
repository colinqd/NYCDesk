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

#include "nycdesk/unlock/platform.hpp"

namespace nycdesk {
namespace unlock {
namespace detail {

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
