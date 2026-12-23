// 会话锁状态的**现场判据**（服务、会话内助手、宿主三方共用同一份）。
//
// 为什么这里必须有一份、而不是各处自己查一次：这个仓库曾有**同一句话的几处真相** ——
// 助手用 `WTSSessionInfoEx.SessionFlags` 判锁态、宿主用 WTS 通知判锁态，两处可以在同一台
// 机器上同时给出相反结论（NYCD-322 的现场）。
//
// 三条现场事实，每条都有它**能证明**和**不能证明**的范围（2026-12-20 在开发机上逐条实测）：
//
//   1. 前台窗口属于 `LockApp.exe` / `LogonUI.exe`（`GetForegroundWindow` +
//      `GetWindowThreadProcessId`，只读 PID，不需要打开进程）。
//      实测：普通用户可读；**它天然是本会话的**（前台窗口按会话划分），所以既能证明「锁着」
//      也能证明「没锁」。这是宿主（非提权）唯一可信的那一条。
//   2. 当前输入桌面名叫 `Winlogon`。实测：普通用户 `OpenInputDesktop` 成功、能读名字；
//      但**只能证明「锁着」** —— 只显示时钟的锁屏态输入桌面仍是 `Default`（时钟画面是
//      `LockApp` 在 Default 桌面上的全屏窗口），所以「桌面不是 Winlogon」不等于「没锁」。
//   3. 目标会话里 `LogonUI.exe` 存活。实测：普通用户能枚举进程**名字**（`CreateToolhelp32Snapshot`
//      看到 380 条、含 SYSTEM 的 `winlogon.exe`），但 `ProcessIdToSessionId` 对 SYSTEM 进程
//      返回失败（`ERROR_ACCESS_DENIED`）、`OpenProcess` 同样被拒 —— 所以**非提权宿主判断不了
//      它属于哪个会话**；服务与助手（SYSTEM）能。
//
// 判据：
//   锁着   = 前台是锁屏界面 ‖ 输入桌面是 Winlogon ‖ 目标会话里 LogonUI 存活；
//   没锁   = 前台读到了且不是锁屏界面 ‖（能判断会话时）目标会话里没有 LogonUI；
//   其余   = 不知道（**不猜**）。「桌面不是 Winlogon」刻意**不**算「没锁」。
//
// 关于 `WTSSessionInfoEx.SessionFlags`（`WTS_SESSIONSTATE_LOCK == 0`，见 `wtsapi32.h:462`）：
// 实测记录互相矛盾（NYCD-322 现场锁屏/解锁都读到 0；本批同一台机器解锁态读到 1），
// 只留作日志证据（`wts_flags=…`），不进任何判断。
//
// 代价：「刚锁上、前台还没切到锁屏界面」的几百毫秒会被判成没锁（或者不知道）。
// 宁可晚一点说锁着，也不许把口令打在用户自己的窗口上（2026-11-30 事故就是少了一层保守）。

#include "win_detail.hpp"

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <atomic>

// objbase.h 必须在 uiautomationclient.h 之前：后者用 `interface` 与 `MIDL_INTERFACE`
// 声明 IUIAutomation*，而 `interface` 这个宏由 objbase.h/combaseapi.h 提供。
// 本工程定义了 WIN32_LEAN_AND_MEAN，windows.h 不会替我们带进来 —— MSVC 下缺它会在
// uiautomationclient.h 里连片报 C4430/C2146（MinGW 的头文件恰好自带，所以只有 MSVC 红）。
#include <objbase.h>
#include <uiautomationclient.h>

#include <tlhelp32.h>
#include <wtsapi32.h>

#include <cstdio>
#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {
namespace {

// DESKTOP_ALL_ACCESS = STANDARD_RIGHTS_REQUIRED | 0x01FF。MinGW 的 winuser.h 不导出这个名字，
// 所以写字面量：少了 SWITCHDESKTOP 时 SwitchDesktop 会失败，而 SetThreadDesktop 仍然成功
// —— 那时候 SendInput 打的是旧桌面（inject_win.cpp 里有同一处实测记录）。
constexpr DWORD kDesktopAllAccess = 0x000F01FFu;
// 掀幕布之后等**系统自己**把输入桌面交给 Winlogon 的上限。系统切是同步的（锁屏界面
// 收到点击就切），5 秒是「慢机器也够」与「不让用户对着黑屏干等」之间的折中。
constexpr DWORD kSystemSwitchWaitMs = 5000;
// 单条日志的上限：助手在锁屏态反复失败时会给同一行刷几十次，没有上限就是把用户磁盘当日志。
constexpr std::uint64_t kHelperLogMaxBytes = 512u * 1024u;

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

// 锁屏界面的两个进程名：时钟画面是 LockApp，口令框/登录界面是 LogonUI。
struct LockScreenPids {
  DWORD lockapp{0};
  DWORD logonui{0};
  // 枚举是否**完整**走完（`Process32Next` 以 `ERROR_NO_MORE_FILES` 结束）。
  // 有受保护进程时枚举会中途失败，这时「没找到」不等于「不存在」。
  bool complete{false};
};

bool FindLockScreenProcesses(LockScreenPids* pids, std::string* detail) {
  if (pids == nullptr) {
    return false;
  }
  *pids = LockScreenPids{};
  const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("CreateToolhelp32Snapshot 失败", ::GetLastError());
    }
    return false;
  }
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (::Process32FirstW(snapshot, &entry) == FALSE) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("Process32First 失败", ::GetLastError());
    }
    ::CloseHandle(snapshot);
    return false;
  }
  for (;;) {
    if (EqualsIgnoreCase(entry.szExeFile, L"lockapp.exe")) {
      pids->lockapp = entry.th32ProcessID;
    } else if (EqualsIgnoreCase(entry.szExeFile, L"logonui.exe")) {
      pids->logonui = entry.th32ProcessID;
    }
    entry.dwSize = sizeof(entry);
    if (::Process32NextW(snapshot, &entry) != FALSE) {
      continue;
    }
    const DWORD error = ::GetLastError();
    pids->complete = error == ERROR_NO_MORE_FILES;
    if (!pids->complete && detail != nullptr) {
      *detail = detail::Win32Text("Process32Next 中途失败（枚举不完整）", error);
    }
    break;
  }
  ::CloseHandle(snapshot);
  return true;
}

// 前台窗口的 PID。**不需要打开进程**，所以非提权宿主也能读（实测）。
bool ForegroundPid(DWORD* pid, std::string* detail) {
  if (pid == nullptr) {
    return false;
  }
  *pid = 0;
  const HWND window = ::GetForegroundWindow();
  if (window == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("GetForegroundWindow 没有窗口", ::GetLastError());
    }
    return false;
  }
  *pid = ::GetWindowThreadProcessId(window, nullptr);
  if (*pid == 0) {
    if (detail != nullptr) {
      *detail = "GetWindowThreadProcessId 没有给出 PID";
    }
    return false;
  }
  return true;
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

// WTSSessionInfoEx 的 SessionFlags。**只当兜底与日志证据**，不覆盖另外三条现场事实
// （见文件头：本机 NYCD-322 记录过「锁屏与解锁都读到 0」，让它单独决定锁态会把宿主
// 变成恒报「已锁」）。Win8+ 的语义是 LOCK=0 / UNLOCK=1。
struct WtsLockFlag {
  bool known{false};
  bool locked{false};
  std::string text;
};

WtsLockFlag QueryWtsLockFlag(int session_id) {
  WtsLockFlag flag;
  PWTSINFOEXW info = nullptr;
  DWORD bytes = 0;
  if (!::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, static_cast<DWORD>(session_id),
                                     WTSSessionInfoEx, reinterpret_cast<LPWSTR*>(&info), &bytes)) {
    flag.text = "wts=err" + std::to_string(::GetLastError());
    return flag;
  }
  flag.text = "wts=unreadable";
  if (info != nullptr && info->Level == 1) {
    const LONG flags = info->Data.WTSInfoExLevel1.SessionFlags;
    flag.text = "wts_flags=" + std::to_string(flags) +
                "(lock_constant=" + std::to_string(WTS_SESSIONSTATE_LOCK) + ")";
    // 只认两个明确取值：别的值（含 -1）一律当「不知道」，不猜。
    if (flags == WTS_SESSIONSTATE_LOCK) {
      flag.known = true;
      flag.locked = true;
    } else if (flags == WTS_SESSIONSTATE_UNLOCK) {
      flag.known = true;
      flag.locked = false;
    }
  }
  if (info != nullptr) {
    ::WTSFreeMemory(info);
  }
  return flag;
}

// 一次性取齐三条事实。每一项都各自带 known：读不到就是「不知道」，不是「否」。
struct LockEvidence {
  bool foreground_known{false};
  bool foreground_lock_screen{false};
  bool desktop_known{false};
  bool desktop_secure{false};
  bool logonui_known{false};
  bool logonui_alive{false};
  // 系统里 LogonUI 的 pid（0 = 没有）。`logonui_known` 是「能不能判它属于本会话」，
  // 非提权宿主判不了归属，但**看得到这个进程存在** —— 这两件事必须分开。
  DWORD logonui_pid{0};
  bool wts_known{false};
  bool wts_locked{false};
};

LockEvidence GatherLockEvidence(int session_id, std::string* detail) {
  LockEvidence evidence;
  LockScreenPids pids;
  std::string pids_detail;
  const bool listed = FindLockScreenProcesses(&pids, &pids_detail);

  // 前台：只比 PID，不打开进程 —— 这是非提权宿主唯一能用的那一条。
  DWORD foreground = 0;
  std::string foreground_detail;
  if (ForegroundPid(&foreground, &foreground_detail)) {
    evidence.foreground_known = true;
    evidence.foreground_lock_screen =
        (pids.lockapp != 0 && foreground == pids.lockapp) ||
        (pids.logonui != 0 && foreground == pids.logonui);
  }

  std::string desktop_name;
  std::string desktop_detail;
  {
    const HDESK desktop = ::OpenInputDesktop(0, FALSE, kDesktopAllAccess);
    if (desktop != nullptr) {
      if (DesktopNameOf(desktop, &desktop_name)) {
        evidence.desktop_known = true;
        evidence.desktop_secure = IsSecureDesktopName(desktop_name);
      }
      ::CloseDesktop(desktop);
    } else {
      desktop_detail = detail::Win32Text("OpenInputDesktop 失败", ::GetLastError());
    }
  }

  // LogonUI 属于哪个会话：SYSTEM 侧（服务/助手）能判，非提权宿主判不了 —— 那时它是「不知道」。
  if (listed && pids.logonui != 0) {
    evidence.logonui_pid = pids.logonui;
    DWORD owner = 0xFFFFFFFFu;
    if (::ProcessIdToSessionId(pids.logonui, &owner) != FALSE) {
      evidence.logonui_known = true;
      evidence.logonui_alive = owner == static_cast<DWORD>(session_id);
    }
  } else if (listed && pids.complete && pids.logonui == 0) {
    // 枚举完整且确实没有 LogonUI：这一条对所有身份都成立。
    evidence.logonui_known = true;
    evidence.logonui_alive = false;
  }

  const WtsLockFlag wts = QueryWtsLockFlag(session_id);
  evidence.wts_known = wts.known;
  evidence.wts_locked = wts.locked;

  if (detail != nullptr) {
    *detail = "foreground=" +
              (evidence.foreground_known
                   ? (evidence.foreground_lock_screen ? "lock_screen" : "other")
                   : ("?" + foreground_detail)) +
              " input_desktop=" + (evidence.desktop_known ? desktop_name : ("?" + desktop_detail)) +
              " logonui=" +
              (evidence.logonui_known ? (evidence.logonui_alive ? "alive" : "absent")
                                      : "unknown") +
              (listed && !pids_detail.empty() ? (" (" + pids_detail + ")") : "") + " " +
              wts.text;
  }
  return evidence;
}

}  // namespace

bool IsLogonUIRunning(int session_id, bool* running, bool* known, std::string* detail) {
  if (running == nullptr || known == nullptr || session_id < 0) {
    return false;
  }
  *running = false;
  *known = false;
  LockScreenPids pids;
  std::string pids_detail;
  if (!FindLockScreenProcesses(&pids, &pids_detail)) {
    if (detail != nullptr) {
      *detail = pids_detail;
    }
    return false;
  }
  const bool listed = pids.logonui != 0;
  if (!listed) {
    // 「没找到」只有在枚举完整时才算「没有」。
    *known = pids.complete;
    if (detail != nullptr) {
      *detail = pids.complete ? "没有 LogonUI" : ("枚举不完整：" + pids_detail);
    }
    return true;
  }
  DWORD owner = 0xFFFFFFFFu;
  if (::ProcessIdToSessionId(pids.logonui, &owner) == FALSE) {
    // 非提权调用方在这里必然失败（SYSTEM 进程）：如实说「不知道」，不猜。
    if (detail != nullptr) {
      *detail = detail::Win32Text("ProcessIdToSessionId(LogonUI) 失败", ::GetLastError());
    }
    return true;
  }
  *known = true;
  *running = owner == static_cast<DWORD>(session_id);
  if (detail != nullptr) {
    *detail = "LogonUI pid=" + std::to_string(pids.logonui) + " session=" + std::to_string(owner);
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

SessionLockState QuerySessionLock(int session_id, std::string* detail) {
  if (session_id < 0) {
    if (detail != nullptr) {
      *detail = "会话号非法";
    }
    return SessionLockState::Unknown;
  }
  const LockEvidence evidence = GatherLockEvidence(session_id, detail);
  if (evidence.foreground_lock_screen || evidence.desktop_secure || evidence.logonui_alive) {
    return SessionLockState::Locked;
  }
  // 「没锁」要有**本会话**的否定证据。注意：输入桌面不是 Winlogon **不**算（时钟锁屏就是
  // Default），枚举里没有 LogonUI 只在「枚举完整」时才算 —— 两者都已在 GatherLockEvidence 里
  // 标成 known=false。
  // 解锁的否定证据**只能**来自「能确定 LogonUI 的会话归属且它不在」。
  //
  // 2026-12-22 回归：锁屏时前台窗口属于 Default 桌面上的残留窗口（实测
  // `foreground_pid=26980`，而 `logonui_pid=19436` 就在跑），于是
  // 「前台不是锁屏界面」把锁着的机器判成解锁 —— 宿主拆掉共享、把用户留在黑屏上。
  if (evidence.logonui_known && !evidence.logonui_alive) {
    return SessionLockState::Unlocked;
  }
  // 归属判不出来、但系统里确实有 LogonUI 进程：保守判「锁着」。
  // 判错方向的代价不对称 —— 误判「锁着」只是多留一会儿共享，误判「解锁」会拆掉画面。
  if (!evidence.logonui_known && evidence.logonui_pid != 0) {
    return SessionLockState::Locked;
  }
  if (evidence.foreground_known && !evidence.foreground_lock_screen) {
    return SessionLockState::Unlocked;
  }
  // 三条现场事实都判不出来时才用 WTS 的会话锁标志兜底。**只兜底、不覆盖**：
  // 本机 NYCD-322 记录过「锁屏与解锁都读到 0」，让它单独决定锁态会把宿主变成恒报「已锁」。
  // 兜底的价值在「非提权宿主既读不到 LogonUI 的会话归属、前台又读不到」的那一类现场。
  if (evidence.wts_known) {
    return evidence.wts_locked ? SessionLockState::Locked : SessionLockState::Unlocked;
  }
  return SessionLockState::Unknown;
}

bool IsSessionLocked(int session_id, bool* locked, std::string* detail) {
  if (locked == nullptr) {
    return false;
  }
  const SessionLockState state = QuerySessionLock(session_id, detail);
  if (state == SessionLockState::Unknown) {
    return false;
  }
  *locked = state == SessionLockState::Locked;
  return true;
}

bool IsLockScreenForeground(std::string* detail, bool* known) {
  if (known == nullptr) {
    return false;
  }
  *known = false;
  LockScreenPids pids;
  std::string pids_detail;
  if (!FindLockScreenProcesses(&pids, &pids_detail)) {
    if (detail != nullptr) {
      *detail = pids_detail;
    }
    return false;
  }
  DWORD foreground = 0;
  std::string foreground_detail;
  if (!ForegroundPid(&foreground, &foreground_detail)) {
    if (detail != nullptr) {
      *detail = foreground_detail;
    }
    return false;
  }
  *known = true;
  const bool lock_screen = (pids.lockapp != 0 && foreground == pids.lockapp) ||
                            (pids.logonui != 0 && foreground == pids.logonui);
  if (detail != nullptr) {
    *detail = "foreground_pid=" + std::to_string(foreground) + " lockapp=" +
              std::to_string(pids.lockapp) + " logonui=" + std::to_string(pids.logonui) +
              (lock_screen ? " (锁屏界面在前台)" : " (前台不是锁屏界面)");
  }
  return lock_screen;
}

LockForensics GatherLockForensics() {
  LockForensics forensics;
  LockScreenPids pids;
  (void)FindLockScreenProcesses(&pids, nullptr);
  forensics.lockapp_pid = pids.lockapp;
  forensics.logonui_pid = pids.logonui;
  DWORD foreground = 0;
  if (ForegroundPid(&foreground, nullptr)) {
    forensics.foreground_known = true;
    forensics.foreground_pid = foreground;
  }
  return forensics;
}

namespace {

struct CredentialScan {
  unsigned long logonui_pid{0};
  bool found{false};
  HWND window{nullptr};
  std::string seen;
};

BOOL CALLBACK CredentialScanProc(HWND window, LPARAM param) {
  auto* scan = reinterpret_cast<CredentialScan*>(param);
  const bool visible = ::IsWindowVisible(window) != FALSE;
  wchar_t class_name[256] = L"";
  const int length = ::GetClassNameW(window, class_name, 256);
  if (length <= 0) {
    return TRUE;
  }
  const std::string name = Narrow(std::wstring(class_name, static_cast<std::size_t>(length)));
  DWORD pid = 0;
  ::GetWindowThreadProcessId(window, &pid);
  if (IsCredentialWindow(visible, pid, scan->logonui_pid, name)) {
    scan->found = true;
    scan->window = window;
    return FALSE;  // 找到了，停止枚举
  }
  // 没找到时把看到的类名带回去：下一次现场靠它判断「是判据不对」还是「界面真没出来」。
  if (visible && scan->seen.size() < 240) {
    if (!scan->seen.empty()) {
      scan->seen += ", ";
    }
    scan->seen += name + "@" + std::to_string(pid);
  }
  return TRUE;
}

}  // namespace

bool WaitForCredentialWindow(unsigned long timeout_ms, HWND* window, std::string* detail) {
  // LogonUI 的 pid 每拍重取：它可能在等的过程里重启（解锁→再锁）。
  LockScreenPids pids;
  (void)FindLockScreenProcesses(&pids, nullptr);
  const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
  std::string seen;
  for (;;) {
    CredentialScan scan;
    scan.logonui_pid = pids.logonui;
    ::EnumWindows(&CredentialScanProc, reinterpret_cast<LPARAM>(&scan));
    if (scan.found) {
      if (window != nullptr) {
        *window = scan.window;
      }
      return true;
    }
    seen = scan.seen;
    if (::GetTickCount64() >= deadline) {
      break;
    }
    ::Sleep(100);
  }
  if (detail != nullptr) {
    *detail = "凭据框在 " + std::to_string(timeout_ms) + "ms 内没有出现（桌面上的窗口：" +
              (seen.empty() ? std::string("无") : seen) + "）";
  }
  return false;
}

namespace {

// COM 的 RAII：口令框回读与聚焦都要走 UIA，两条路径共用这一套，免得各自写一遍
// CoInitializeEx/CoUninitialize 与 Release 配对（漏一个就是进程级泄漏）。
struct ComScope {
  bool ok{false};
  HRESULT hr{S_OK};
  ComScope() {
    hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ok = SUCCEEDED(hr);
  }
  ~ComScope() {
    if (ok) {
      ::CoUninitialize();
    }
  }
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;
};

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
};

// 把一个 UIA 元素读成候选。读不到的属性按「不具备」处理 —— 定位器宁可少一个加分项，
// 也不要因为某个属性不支持就整条放弃（那正是 IsPassword 单判据的病）。
void FillCandidate(IUIAutomationElement* element, CredentialEditCandidate* candidate) {
  BOOL flag = FALSE;
  if (SUCCEEDED(element->get_CurrentIsEnabled(&flag))) {
    candidate->enabled = flag != FALSE;
  }
  flag = FALSE;
  if (SUCCEEDED(element->get_CurrentIsOffscreen(&flag))) {
    candidate->offscreen = flag != FALSE;
  }
  flag = FALSE;
  if (SUCCEEDED(element->get_CurrentIsKeyboardFocusable(&flag))) {
    candidate->keyboard_focusable = flag != FALSE;
  }
  flag = FALSE;
  if (SUCCEEDED(element->get_CurrentHasKeyboardFocus(&flag))) {
    candidate->focused = flag != FALSE;
  }
  flag = FALSE;
  if (SUCCEEDED(element->get_CurrentIsPassword(&flag))) {
    candidate->is_password = flag != FALSE;
  }
  IUIAutomationValuePattern* pattern = nullptr;
  const HRESULT hr = element->GetCurrentPatternAs(
      UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern), reinterpret_cast<void**>(&pattern));
  candidate->has_value_pattern = SUCCEEDED(hr) && pattern != nullptr;
  if (pattern != nullptr) {
    pattern->Release();
  }
}

// 在凭据面里定位口令框。三级退让，因为「凭据面窗口在」不等于「UIA 树里有 IsPassword」：
//   1. IsPassword 的后代（最准，但 2026-12-21 窗口 4 实测没命中）；
//   2. ControlType=Edit 的后代里按 ChooseCredentialEdit 排序（可编辑 + 可聚焦）；
//   3. 当前有焦点的元素（键盘输入真的会落到它身上，这是打字需要的最后一条性质）。
// 成功时 *out 带一个已 AddRef 的元素，调用方负责 Release。
bool LocateCredentialEdit(IUIAutomation* automation, HWND credential, IUIAutomationElement** out,
                          std::string* detail) {
  *out = nullptr;
  ComPtr<IUIAutomationElement> root;
  HRESULT hr = automation->ElementFromHandle(credential, root.out());
  if (FAILED(hr) || root.value == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("UIA ElementFromHandle 失败", static_cast<DWORD>(hr));
    }
    return false;
  }

  VARIANT want{};
  ::VariantInit(&want);
  want.vt = VT_BOOL;
  want.boolVal = VARIANT_TRUE;
  ComPtr<IUIAutomationCondition> password_condition;
  hr = automation->CreatePropertyCondition(UIA_IsPasswordPropertyId, want,
                                           password_condition.out());
  if (SUCCEEDED(hr) && password_condition.value != nullptr) {
    ComPtr<IUIAutomationElement> box;
    hr = root.value->FindFirst(TreeScope_Descendants, password_condition.value, box.out());
    if (SUCCEEDED(hr) && box.value != nullptr) {
      *out = box.value;
      box.value = nullptr;  // 所有权交给调用方
      return true;
    }
  }

  VARIANT edit_want{};
  ::VariantInit(&edit_want);
  edit_want.vt = VT_I4;
  edit_want.lVal = UIA_EditControlTypeId;
  ComPtr<IUIAutomationCondition> edit_condition;
  hr = automation->CreatePropertyCondition(UIA_ControlTypePropertyId, edit_want,
                                           edit_condition.out());
  if (SUCCEEDED(hr) && edit_condition.value != nullptr) {
    ComPtr<IUIAutomationElementArray> array;
    hr = root.value->FindAll(TreeScope_Descendants, edit_condition.value, array.out());
    int count = 0;
    if (SUCCEEDED(hr) && array.value != nullptr && SUCCEEDED(array.value->get_Length(&count)) &&
        count > 0) {
      std::vector<IUIAutomationElement*> elements(static_cast<std::size_t>(count), nullptr);
      std::vector<CredentialEditCandidate> candidates(static_cast<std::size_t>(count));
      for (int i = 0; i < count; ++i) {
        IUIAutomationElement* element = nullptr;
        if (FAILED(array.value->GetElement(i, &element))) {
          continue;
        }
        elements[static_cast<std::size_t>(i)] = element;
        FillCandidate(element, &candidates[static_cast<std::size_t>(i)]);
      }
      const int chosen = ChooseCredentialEdit(candidates.data(), candidates.size());
      for (int i = 0; i < count; ++i) {
        IUIAutomationElement* element = elements[static_cast<std::size_t>(i)];
        if (element == nullptr) {
          continue;
        }
        if (i == chosen) {
          *out = element;  // 所有权交给调用方
        } else {
          element->Release();
        }
      }
      if (*out != nullptr) {
        return true;
      }
    }
  }

  // 最后一条：当前有焦点的元素。它可能不在凭据面窗口的子树里（XAML 岛是独立 HWND），
  // 但「有焦点」本身就是「键盘输入会落到这里」的证据。
  ComPtr<IUIAutomationElement> focused;
  hr = automation->GetFocusedElement(focused.out());
  if (SUCCEEDED(hr) && focused.value != nullptr) {
    CredentialEditCandidate candidate;
    FillCandidate(focused.value, &candidate);
    if (candidate.enabled && !candidate.offscreen && candidate.has_value_pattern) {
      *out = focused.value;
      focused.value = nullptr;
      return true;
    }
  }

  if (detail != nullptr) {
    *detail = "UIA 在凭据面里定位不到口令框（IsPassword / Edit / 焦点元素三级都没命中）";
  }
  return false;
}

// 打开 UIA 并定位口令框。两条对外路径（聚焦、回读）共用，避免各写一份 COM 初始化。
bool OpenCredentialEdit(HWND credential, ComScope* com, ComPtr<IUIAutomation>* automation,
                        IUIAutomationElement** box, std::string* detail) {
  if (credential == nullptr) {
    if (detail != nullptr) {
      *detail = "凭据面窗口句柄为空";
    }
    return false;
  }
  if (!com->ok) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("CoInitializeEx 失败", static_cast<DWORD>(com->hr));
    }
    return false;
  }
  const HRESULT hr = ::CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                        __uuidof(IUIAutomation),
                                        reinterpret_cast<void**>(automation->out()));
  if (FAILED(hr) || automation->value == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("CoCreateInstance(CUIAutomation) 失败", static_cast<DWORD>(hr));
    }
    return false;
  }
  return LocateCredentialEdit(automation->value, credential, box, detail);
}

}  // namespace

bool ActivateCredentialWindow(HWND window, std::string* detail) {
  if (window == nullptr) {
    if (detail != nullptr) {
      *detail = "凭据面窗口句柄为空";
    }
    return false;
  }
  // SetForegroundWindow 在安全桌面上经常「返回成功但没生效」，所以每一步之后都回读
  // 前台窗口，而不是相信返回值。
  ::SetForegroundWindow(window);
  ::BringWindowToTop(window);
  ::SetActiveWindow(window);
  ::SetFocus(window);
  const HWND foreground = ::GetForegroundWindow();
  if (foreground == window) {
    return true;
  }
  if (detail != nullptr) {
    *detail = foreground == nullptr ? "激活后前台仍为空（GetForegroundWindow 没有窗口）"
                                    : "激活后前台不是凭据面窗口";
  }
  return false;
}

bool ReadCredentialTextLength(HWND credential, unsigned long* length, std::string* detail) {
  if (length == nullptr) {
    return false;
  }
  // 现代登录界面是 XAML：口令框不是 HWND 编辑框，WM_GETTEXTLENGTH 拿不到东西，
  // 只有 UIA 的 ValuePattern 能读到它。读到的文本**立刻清零**，日志里只留长度。
  ComScope com;
  ComPtr<IUIAutomation> automation;
  ComPtr<IUIAutomationElement> box;
  if (!OpenCredentialEdit(credential, &com, &automation, box.out(), detail)) {
    return false;
  }
  ComPtr<IUIAutomationValuePattern> value_pattern;
  const HRESULT hr = box.value->GetCurrentPatternAs(
      UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern),
      reinterpret_cast<void**>(value_pattern.out()));
  if (FAILED(hr) || value_pattern.value == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("UIA 口令框没有 ValuePattern", static_cast<DWORD>(hr));
    }
    return false;
  }
  BSTR text = nullptr;
  const HRESULT read = value_pattern.value->get_CurrentValue(&text);
  if (FAILED(read)) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("UIA get_CurrentValue 失败", static_cast<DWORD>(read));
    }
    return false;
  }
  *length = text != nullptr ? static_cast<unsigned long>(::SysStringLen(text)) : 0UL;
  if (text != nullptr) {
    // 口令明文只在这一刻存在于本进程，读完立刻抹掉；日志里只有长度。
    ::SecureZeroMemory(text, ::SysStringByteLen(text));
    ::SysFreeString(text);
  }
  return true;
}

HDESK OpenSecureInputDesktop(std::string* detail, std::string* desktop_name,
                             bool session_locked) {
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
  // 输入桌面还不是 Winlogon（时钟锁屏的稳态：input_desktop=Default，LockApp 的全屏窗口
  // 盖在 Winlogon 上）。显式打开安全桌面并把它切成输入桌面 —— 宿主/服务进程看不到会话 1
  // 的 winsta0，所以这一步只有**会话内**的助手能做。
  //
  // 切桌面之前必须确认「此刻确实锁着」，否则会把用户从自己的桌面上踢走（2026-11-30 事故）。
  // 判据优先用调用方给的 `session_locked`（SYSTEM 侧看目标会话里 LogonUI 存活），
  // **不再把前台窗口当唯一闸门**：2026-12-21 实测同一个锁屏稳态下，会话内助手读到
  // foreground=other、只读探针读到 fg=LockApp 全屏 —— 同一个状态两个答案，拿它当闸门
  // 等于随机拒绝（NYCD-326 的现场）。前台是锁屏界面时仍然放行，那是另一条独立证据。
  if (!session_locked) {
    std::string foreground_detail;
    bool foreground_known = false;
    const bool lock_screen_front = IsLockScreenForeground(&foreground_detail, &foreground_known);
    if (!foreground_known || !lock_screen_front) {
      if (detail != nullptr) {
        *detail = "会话未锁定且前台不是锁屏界面，拒绝切换安全桌面（" +
                  (foreground_detail.empty() ? std::string("前台读不到") : foreground_detail) + "）";
      }
      return nullptr;
    }
  }
  // **绝不自己 `SwitchDesktop(Winlogon)`。**
  //
  // 2026-12-23 把 `helper-1.log` 全部首帧和它之前最近一次事件对齐，**0 例外**：
  //
  //   `幕布已掀 ok=1 desktop=Default`（在幕布态掀一下 → 系统自己切 Winlogon）
  //       → 首帧 `printwindow luma=15.9 spread=26.7`，18/18 成功；
  //   `注入目标 ... switched=1`（解锁助手自己 `SwitchDesktop(Winlogon)`）
  //       → 首帧 `bitblt luma=0.0 spread=0.0`，之后整段锁屏会话一路纯黑。
  //
  // 三个决定性现场：
  //   * 17:13 同一会话：17:13:43 `ok=1` → 17:13:49 首帧 15.9 → 17:14:20 系统回 Default
  //     → **17:14:43 `switched=1`** → 17:14:49 `luma=0.0`。中间没解锁。
  //   * 14:26:30 `switched=1` → 之后 10 分钟每次助手重启都是 `ok=skip` + `luma=0.0`，
  //     直到 15:04 用户自己动了锁屏（系统自己重画）才回到 15.9。
  //   * 18:59:52 `switched=1` → 19:00:38 起到 19:59 十次首帧全 0.0，直到 07:22 解锁。
  //
  // 所以这条路径**能删就删**：它一旦执行，就把整个锁屏会话弄黑，而且不可逆
  // （之后连 `ok=skip` 也救不回来）。改成在幕布态发一次掀幕布输入，等**系统自己**切。
  {
    std::string reveal_detail;
    const bool revealed = RevealLockScreen(&reveal_detail);
    const ULONGLONG deadline = ::GetTickCount64() + kSystemSwitchWaitMs;
    while (::GetTickCount64() < deadline) {
      ::Sleep(100);
      const HDESK probe = ::OpenInputDesktop(0, FALSE, kDesktopAllAccess);
      if (probe == nullptr) {
        continue;
      }
      std::string probe_name;
      const bool secure_now =
          DesktopNameOf(probe, &probe_name) && IsSecureDesktopName(probe_name);
      if (secure_now && ::SetThreadDesktop(probe)) {
        if (desktop_name != nullptr) {
          *desktop_name = probe_name;
        }
        if (detail != nullptr) {
          *detail = "系统自己切到 " + probe_name + "（掀幕布 " +
                    (revealed ? "ok" : "fail") + " " + reveal_detail + "）";
        }
        return probe;  // switched 保持 false —— 这条路上 DWM 会合成
      }
      ::CloseDesktop(probe);
    }
    if (detail != nullptr) {
      *detail = "掀幕布后系统没把输入桌面交给 Winlogon（" + reveal_detail +
                "）；**不自己切**，因为那会把整个锁屏会话弄黑";
    }
    return nullptr;
  }
}

bool RestoreDefaultDesktop(std::string* detail, std::uint32_t* os_error) {
  // 显式要 DESKTOP_SWITCHDESKTOP：`kDesktopAllAccess` 里有没有这一位不该靠猜，
  // 而 `SwitchDesktop` 失败时给的错误码可能是上一步残留（2026-12-22 现场 win32=183
  // 就是 `child_enum` 留下的 ERROR_ALREADY_EXISTS，不是 SwitchDesktop 自己的错）。
  ::SetLastError(0);
  const HDESK desktop =
      ::OpenDesktopW(L"Default", 0, FALSE, DESKTOP_SWITCHDESKTOP | DESKTOP_READOBJECTS);
  if (desktop == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("OpenDesktop(Default) 失败", ::GetLastError());
    }
    return false;
  }
  ::SetLastError(0);
  const bool switched = ::SwitchDesktop(desktop) != FALSE;
  const DWORD error = switched ? 0 : ::GetLastError();
  ::CloseDesktop(desktop);
  if (os_error != nullptr) {
    *os_error = static_cast<std::uint32_t>(error);
  }
  if (!switched && detail != nullptr) {
    *detail = detail::Win32Text("SwitchDesktop(Default) 失败", error);
  }
  return switched;
}

// 看门狗的上膛截止时刻（GetTickCount64 口径，0 = 没上膛）。
// 进程级：宿主只有一条会话线程会发起解锁，读的一方是看门狗线程，原子量足够。
std::atomic<std::uint64_t> g_desktop_restore_deadline_ms{0};

void ArmDesktopRestore(std::uint32_t window_ms) {
  g_desktop_restore_deadline_ms.store(::GetTickCount64() + window_ms);
}

bool DesktopRestoreArmed() {
  const std::uint64_t deadline = g_desktop_restore_deadline_ms.load();
  return deadline != 0 && ::GetTickCount64() < deadline;
}

void DisarmDesktopRestore() { g_desktop_restore_deadline_ms.store(0); }

bool RevealLockScreen(std::string* detail) {
  const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
  const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
  if (screen_w <= 1 || screen_h <= 1) {
    if (detail != nullptr) {
      *detail = "屏幕尺寸非法";
    }
    return false;
  }
  // 屏幕中央点一下 + 一次 Enter：两者在锁屏幕布上都是无害的「唤醒」动作。
  INPUT inputs[5]{};
  for (int index = 0; index < 3; ++index) {
    inputs[index].type = INPUT_MOUSE;
    inputs[index].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE;
    inputs[index].mi.dx = 32767;
    inputs[index].mi.dy = 32767;
  }
  inputs[1].mi.dwFlags |= MOUSEEVENTF_LEFTDOWN;
  inputs[2].mi.dwFlags |= MOUSEEVENTF_LEFTUP;
  inputs[3].type = INPUT_KEYBOARD;
  inputs[3].ki.wVk = VK_RETURN;
  inputs[4].type = INPUT_KEYBOARD;
  inputs[4].ki.wVk = VK_RETURN;
  inputs[4].ki.dwFlags = KEYEVENTF_KEYUP;
  const UINT sent = ::SendInput(5, inputs, sizeof(INPUT));
  if (detail != nullptr) {
    *detail = "ret=" + std::to_string(static_cast<unsigned>(sent));
  }
  return sent == 5;
}

void AppendHelperLog(int session_id, std::string_view text) {
  // 为什么落盘：`OutputDebugStringA` 只在**调试器所在的会话**能抓到，服务投放进来的助手
  // 跑在用户会话里，NYCD-322 的现场因此一个字都没留下来，两道闸门只能靠猜。
  //
  // 落点必须是**只有 SYSTEM/管理员能访问**的目录：助手以 SYSTEM 追加写，若普通用户能预建
  // `helper-<会话>.log`（`%ProgramData%\NYCDesk\NYCDeskInput` 实测对 Users 有 WD/AD），
  // 那就是一个「SYSTEM 按我的选择去写任意文件」的入口。所以独立子目录 + 私有 SDDL
  // （SY = SYSTEM 全控、BA = Administrators 全控；**连 BU 读都不给**：日志曾是口令
  // 指纹的泄漏面，NYCD-352 F-01）。已存在的旧目录也会被同一次调用重新收紧。
  const std::string directory = DirectoryOf(KeyPathForSession(session_id)) + "\\helper-logs";
  std::string acl_detail;
  if (!IsOk(CreatePrivateDirectoryChain(directory, &acl_detail))) {
    return;  // 建不出收紧的目录就不写：宁可不留证据，也不留一条可被劫持的写路径。
  }
  const std::string path = directory + "\\helper-" + std::to_string(session_id) + ".log";
  const std::wstring wide = Widen(path);
  // OPEN_REPARSE_POINT：不跟随重解析点。任何一个「SYSTEM 会按它写」的句柄都不许跟随链接。
  HANDLE file = ::CreateFileW(wide.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(file, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    // 预建的链接/挂载点：直接放弃这次写入。
    ::CloseHandle(file);
    return;
  }
  // 旧版本留下的日志文件带 BU 的继承 ACE（目录 DACL 收紧不会自动改旧文件）：
  // 每次追加前收一遍；失败就删掉重建，让新文件继承目录的私有 DACL，绝不往一个
  // 仍然对同机其他用户可读的文件里继续写。
  if (!IsOk(RestrictFileToSystemOnly(path, nullptr))) {
    ::CloseHandle(file);
    ::DeleteFileW(wide.c_str());
    file = ::CreateFileW(wide.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                         nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return;
    }
  }
  const std::uint64_t size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
                              static_cast<std::uint64_t>(info.nFileSizeLow);
  if (size > kHelperLogMaxBytes) {
    // 轮转：超过上限就整份重写（不留历史 —— 这份日志是排障用，不是审计记录）。
    ::CloseHandle(file);
    file = ::CreateFileW(wide.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                         nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return;
    }
  }
  // 时间戳用 `GetLocalTime`：`std::localtime` 在 MSVC /W4 /WX 下是 C4996 弃用告警（等于编译失败）。
  SYSTEMTIME local{};
  ::GetLocalTime(&local);
  // 毫秒必须带上：2026-12-21 的「宿主 share=lost ↔ 助手宿主要求停止」谁先谁后，
  // 就是被秒级时间戳糊掉的（两边落在同一秒里，先后不可判）。
  char stamp[40];
  std::snprintf(stamp, sizeof(stamp), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                static_cast<int>(local.wYear), static_cast<int>(local.wMonth),
                static_cast<int>(local.wDay), static_cast<int>(local.wHour),
                static_cast<int>(local.wMinute), static_cast<int>(local.wSecond),
                static_cast<int>(local.wMilliseconds));
  std::string line = std::string(stamp) + " session=" + std::to_string(session_id) + " " +
                     std::string(text) + "\r\n";
  DWORD written = 0;
  (void)::WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
  ::CloseHandle(file);
}

}  // namespace unlock
}  // namespace nycdesk
