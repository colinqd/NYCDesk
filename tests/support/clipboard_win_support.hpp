// Windows 剪贴板测试夹具：读/写/探测交互式剪贴板。
// 放 tests/support 是因为 clipboard_win_test 与 clipboard_win_limit_test 都要保存并恢复
// 用户原文本；各抄一份会让 dup 门禁把夹具复制算成重复代码。

#ifndef NYCDESK_TESTS_SUPPORT_CLIPBOARD_WIN_SUPPORT_HPP_
#define NYCDESK_TESTS_SUPPORT_CLIPBOARD_WIN_SUPPORT_HPP_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace test_support {

// 剪贴板是全系统唯一的资源：别的进程（剪贴板历史/云同步）刚被唤醒时会短暂占住，
// 后端按契约返回 Busy。测试按调用方的正确反应重试，不把正常竞争当失败。
template <typename Fn>
Status RetryBusy(Fn&& fn) {
  Status status = Status::Busy;
  for (int attempt = 0; attempt < 100; ++attempt) {
    status = fn();
    if (status != Status::Busy) {
      return status;
    }
    ::Sleep(20);
  }
  return status;
}

// 读当前剪贴板的文本（没有文本时返回 false）。
inline bool ReadClipboardText(std::wstring* out) {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  bool ok = false;
  if (HANDLE handle = ::GetClipboardData(CF_UNICODETEXT)) {
    if (const auto* text = static_cast<const wchar_t*>(::GlobalLock(handle))) {
      *out = text;
      ::GlobalUnlock(handle);
      ok = true;
    }
  }
  ::CloseClipboard();
  return ok;
}

// 把文本写回剪贴板（恢复用）。
inline bool WriteClipboardText(const std::wstring& text) {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  bool ok = false;
  if (::EmptyClipboard() != 0) {
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL handle = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
      if (void* pointer = ::GlobalLock(handle)) {
        std::memcpy(pointer, text.c_str(), bytes);
        ::GlobalUnlock(handle);
        if (::SetClipboardData(CF_UNICODETEXT, handle) != nullptr) {
          ok = true;
        } else {
          ::GlobalFree(handle);
        }
      } else {
        ::GlobalFree(handle);
      }
    }
  }
  ::CloseClipboard();
  return ok;
}

// 剪贴板能不能用（CI 的 Session 0 里不能）。不能时整条用例跳过。
inline bool ClipboardUsable() {
  if (::OpenClipboard(nullptr) == 0) {
    return false;
  }
  ::CloseClipboard();
  return true;
}

inline bool ReadClipboardTextWithRetry(std::wstring* out) {
  for (int attempt = 0; attempt < 100; ++attempt) {
    if (ReadClipboardText(out)) {
      return true;
    }
    ::Sleep(20);
  }
  return false;
}

// 用例结束把用户原文本放回去；恢复失败也要说出来 —— 静默留下测试串比失败更糟。
inline void RestoreClipboardText(const std::wstring& original, bool had_text, const char* label) {
  if (!had_text) {
    std::printf("%s: restore=skipped reason=original_not_text\n", label);
    return;
  }
  for (int attempt = 0; attempt < 100; ++attempt) {
    if (WriteClipboardText(original)) {
      return;
    }
    ::Sleep(20);
  }
  std::printf("%s: restore=failed\n", label);
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_CLIPBOARD_WIN_SUPPORT_HPP_
