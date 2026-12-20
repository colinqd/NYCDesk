// 会话锁状态的**现场判据**（服务、会话内助手、宿主三方共用同一份）。
//
// 为什么这里必须有一份、而不是各处自己查一次：这个仓库曾有**同一句话的几处真相**——
// 服务侧助手用 `WTSSessionInfoEx.SessionFlags` 判锁态，宿主用 WTS 通知判锁态，
// 两处在同一台机器上可以同时给出相反结论（NYCD-322 的现场）。
//
// 关于 `SessionFlags`（`WTS_SESSIONSTATE_LOCK == 0`，见 `wtsapi32.h`）的实测记录**互相矛盾**：
//   * NYCD-322 的验收现场：锁屏与已解锁两种状态下都读到 0（= 恒报「已锁」）；
//   * 本批同一台机器再测：解锁态读到 1（= 正确）。
// 一个被实测过「读到过假值」的字段不能当唯一判据 —— 它此刻也许是对的，但没有哪一次能证明
// 它这一次是对的。所以判据改成两条**直接**事实：
//   1. 目标会话里 `LogonUI.exe` 存活（安全桌面已经接管输入，口令框才有可能出现）；
//   2. 当前输入桌面就叫 `Winlogon`。
// 那个字段只留在日志里（`wts_flags=…`），供事后解释现场，不进任何判断。
// 代价是「刚锁上、LogonUI 还没起来」的那几百毫秒会被判成未锁屏：宁可晚一点说锁着，
// 也不许把口令打在用户自己的窗口上（2026-11-30 事故就是少了一层这样的保守）。
//
// 另外一条实测：锁屏时 `LockApp.exe` 常驻（时钟画面是 Default 桌面上的全屏窗口，它
// 在解锁态也会留在进程表里），所以它**不是**判据。

#include "win_detail.hpp"

#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <tlhelp32.h>
#include <windows.h>
#include <wtsapi32.h>

#include <cstdio>
#include <string>

namespace nycdesk {
namespace unlock {
namespace {

// DESKTOP_ALL_ACCESS = STANDARD_RIGHTS_REQUIRED | 0x01FF。MinGW 的 winuser.h 不导出这个名字，
// 所以写字面量：少了 SWITCHDESKTOP 时 SwitchDesktop 会失败，而 SetThreadDesktop 仍然成功
// —— 那时候 SendInput 打的是旧桌面（inject_win.cpp 里有同一处实测记录）。
constexpr DWORD kDesktopAllAccess = 0x000F01FFu;
constexpr wchar_t kLogonUIExe[] = L"logonui.exe";

bool EqualsIgnoreCase(const wchar_t* left, const wchar_t* right) noexcept {
  for (std::size_t index = 0;; ++index) {
    wchar_t a = left[index];
    wchar_t b = right[index];
    if (a >= L'A' && a <= L'Z') {
      a = static_cast<wchar_t>(a - L'A' + L'a');
    }
    if (b >= L'A' && b <= L'Z') {
      b = static_cast<wchar_t>(b - L'A' + L'a');
    }
    if (a != b) {
      return false;
    }
    if (a == L'\0') {
      return true;
    }
  }
}

// WTSSessionInfoEx 的 SessionFlags 只能当**日志证据**，不进判据（见文件头）。
// 它的取值决定了一条历史故障的解释：本机恒读到 0，而 0 恰好是 `WTS_SESSIONSTATE_LOCK`。
std::string WtsFlagsEvidence(int session_id) {
  PWTSINFOEXW info = nullptr;
  DWORD bytes = 0;
  if (!::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, static_cast<DWORD>(session_id),
                                     WTSSessionInfoEx, reinterpret_cast<LPWSTR*>(&info), &bytes)) {
    return "wts=err" + std::to_string(::GetLastError());
  }
  std::string text = "wts=unreadable";
  if (info != nullptr && info->Level == 1) {
    text = "wts_flags=" + std::to_string(info->Data.WTSInfoExLevel1.SessionFlags) +
           "(lock_constant=" + std::to_string(WTS_SESSIONSTATE_LOCK) + ")";
  }
  if (info != nullptr) {
    ::WTSFreeMemory(info);
  }
  return text;
}

bool DesktopNameOf(HDESK desktop, std::string* name) {
  if (desktop == nullptr || name == nullptr) {
    return false;
  }
  wchar_t buffer[128] = {};
  DWORD needed = 0;
  if (!::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed)) {
    return false;
  }
  *name = Narrow(std::wstring(buffer));
  return !name->empty();
}

}  // namespace

bool IsLogonUIRunning(int session_id, bool* running, std::string* detail) {
  if (running == nullptr || session_id < 0) {
    return false;
  }
  *running = false;
  const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("CreateToolhelp32Snapshot 失败", ::GetLastError());
    }
    return false;
  }
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  DWORD found_pid = 0;
  if (::Process32FirstW(snapshot, &entry) != FALSE) {
    do {
      if (!EqualsIgnoreCase(entry.szExeFile, kLogonUIExe)) {
        entry.dwSize = sizeof(entry);
        continue;
      }
      DWORD owner = 0xFFFFFFFFu;
      if (::ProcessIdToSessionId(entry.th32ProcessID, &owner) != FALSE &&
          owner == static_cast<DWORD>(session_id)) {
        found_pid = entry.th32ProcessID;
        break;
      }
      entry.dwSize = sizeof(entry);
    } while (::Process32NextW(snapshot, &entry) != FALSE);
  }
  ::CloseHandle(snapshot);
  *running = found_pid != 0;
  if (detail != nullptr) {
    *detail = found_pid != 0 ? ("LogonUI pid=" + std::to_string(found_pid)) : "没有 LogonUI";
  }
  return true;
}

bool QueryInputDesktopName(std::string* name, std::string* detail) {
  if (name == nullptr) {
    return false;
  }
  const HDESK desktop = ::OpenInputDesktop(0, FALSE, kDesktopAllAccess);
  if (desktop == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("OpenInputDesktop 失败", ::GetLastError());
    }
    return false;
  }
  const bool named = DesktopNameOf(desktop, name);
  ::CloseDesktop(desktop);
  if (!named && detail != nullptr) {
    *detail = "输入桌面名字读不到";
  }
  return named;
}

bool IsSessionLocked(int session_id, bool* locked, std::string* detail) {
  if (locked == nullptr || session_id < 0) {
    return false;
  }
  bool logonui = false;
  std::string logonui_detail;
  if (!IsLogonUIRunning(session_id, &logonui, &logonui_detail)) {
    // 连进程表都读不到：不猜「锁着」（那会把口令打出去），也不猜「没锁」（那是谎）。
    if (detail != nullptr) {
      *detail = logonui_detail.empty() ? std::string("LogonUI 探测失败") : logonui_detail;
    }
    return false;
  }
  std::string desktop_name;
  std::string desktop_detail;
  const bool named = QueryInputDesktopName(&desktop_name, &desktop_detail);
  *locked = logonui || (named && IsSecureDesktopName(desktop_name));
  if (detail != nullptr) {
    *detail = "logonui=" + (logonui ? logonui_detail : "none") + " input_desktop=" +
              (named ? desktop_name : ("?" + desktop_detail)) + " " + WtsFlagsEvidence(session_id);
  }
  return true;
}

HDESK OpenSecureInputDesktop(std::string* detail, std::string* desktop_name) {
  std::string name;
  const HDESK input = ::OpenInputDesktop(0, FALSE, kDesktopAllAccess);
  if (input != nullptr) {
    if (DesktopNameOf(input, &name) && IsSecureDesktopName(name)) {
      if (::SetThreadDesktop(input)) {
        if (desktop_name != nullptr) {
          *desktop_name = name;
        }
        return input;
      }
      if (detail != nullptr) {
        *detail = detail::Win32Text("SetThreadDesktop(Winlogon) 失败", ::GetLastError());
      }
      ::CloseDesktop(input);
      return nullptr;
    }
    ::CloseDesktop(input);
  }
  // 输入桌面还不是 Winlogon（时钟锁屏常见）：显式打开安全桌面并把它切成输入桌面。
  // 宿主/服务进程看不到会话 1 的 winsta0，所以这一步只有**会话内**的助手能做。
  const HDESK secure = ::OpenDesktopW(L"Winlogon", 0, FALSE, kDesktopAllAccess);
  if (secure == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("OpenDesktop(Winlogon) 失败", ::GetLastError());
    }
    return nullptr;
  }
  if (!::SwitchDesktop(secure)) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("SwitchDesktop(Winlogon) 失败", ::GetLastError());
    }
    ::CloseDesktop(secure);
    return nullptr;
  }
  if (!::SetThreadDesktop(secure)) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("SetThreadDesktop(Winlogon) 失败", ::GetLastError());
    }
    ::CloseDesktop(secure);
    return nullptr;
  }
  std::string resolved;
  if (!DesktopNameOf(secure, &resolved) || !IsSecureDesktopName(resolved)) {
    if (detail != nullptr) {
      *detail = "切到 Winlogon 之后桌面名仍不是 Winlogon（'" +
                (resolved.empty() ? std::string("?") : resolved) + "'）";
    }
    ::CloseDesktop(secure);
    return nullptr;
  }
  if (desktop_name != nullptr) {
    *desktop_name = resolved;
  }
  return secure;
}

void AppendHelperLog(int session_id, std::string_view text) {
  // 为什么落盘：`OutputDebugStringA` 只在**调试器所在的会话**能抓到，服务投放进来的助手
  // 跑在用户会话里，NYCD-322 的现场因此一个字都没留下来，两条闸门只能靠猜。
  const std::string path = DirectoryOf(KeyPathForSession(session_id)) + "\\helper-" +
                          std::to_string(session_id) + ".log";
  const HANDLE file = ::CreateFileW(Widen(path).c_str(), FILE_APPEND_DATA,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  // 时间戳用 `GetLocalTime`：`std::localtime` 在 MSVC /W4 /WX 下是 C4996 弃用告警（等于编译失败），
  // 而这个文件本来就只在 Windows 上编。
  SYSTEMTIME local{};
  ::GetLocalTime(&local);
  char stamp[32];
  std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d",
                static_cast<int>(local.wYear), static_cast<int>(local.wMonth),
                static_cast<int>(local.wDay), static_cast<int>(local.wHour),
                static_cast<int>(local.wMinute), static_cast<int>(local.wSecond));
  std::string line = std::string(stamp) + " session=" + std::to_string(session_id) + " " +
                     std::string(text) + "\r\n";
  DWORD written = 0;
  (void)::WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
  ::CloseHandle(file);
}

}  // namespace unlock
}  // namespace nycdesk
