// 会话内助手：**唯一**在锁屏安全桌面上输入口令的地方。
//
// 为什么必须是独立进程：服务跑在会话 0，用户桌面在会话 1。会话 0 的进程无论如何都
// 拿不到会话 1 的 Winlogon 桌面（那是每个会话各自的 winsta0）。所以服务用
// CreateProcessAsUser（自身 SYSTEM 令牌 + TokenSessionId 改到目标会话）把本进程
// 「投放」进会话 1，由它去 OpenInputDesktop。
//
// 口令的三条硬约束（每一条都有对应实现，不是口号）：
//   1. **不进命令行**：进程列表对同机所有用户可见，argv 里的口令等于公开。所以走匿名管道。
//   2. **不落盘、不进日志**：本文件的日志只有会话号、退出码与 OS 错误码。
//   3. **用完立刻清零**：口令缓冲、SendInput 的 INPUT 数组（里面逐字符带着口令码元）
//      在离开作用域前都被 Zeroize。
//
// 失败即拒绝：任何一步不能确认「现在是锁屏态」，就直接退出，**绝不注入**——解锁口令
// 打到用户正在用的桌面上，等于把密码打给前台应用。

#include "win_detail.hpp"

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>
// WTSSessionInfoEx / WTS_SESSIONSTATE_LOCK 都在 wtsapi32.h 里（_WIN32_WINNT >= 0x0601）。
// 锁状态只有这一个权威源：事件日志取决于审计策略，LockApp 进程可能常驻，安全桌面是否可见
// 只能靠眼睛——都不适合当判据。
#include <wtsapi32.h>

#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace unlock {
namespace {

constexpr DWORD kUnlockWaitMs = 9000;
constexpr DWORD kUnlockPollMs = 200;
// 唤醒登录界面的那一下（见 RunUnlockHelper）。
constexpr DWORD kWakeSettleMs = 500;
constexpr std::size_t kInputBatch = 32;

// 退出码：服务据此映射成解锁结论。与 AckStatus 不同——这里只有「进程视角」的结果。
constexpr int kExitOk = 0;
constexpr int kExitRejected = 2;
constexpr int kExitNotLocked = 3;
constexpr int kExitUnavailable = 4;
constexpr int kExitInternal = 5;

void LogHelper(const std::string& text) {
  // 只写诊断通道，且只允许会话号/错误码这类非秘密信息。
  const std::string line = "NYCDeskInput-helper: " + text + "\n";
  ::OutputDebugStringA(line.c_str());
}

// 从 stdin 读 u32 长度 + 口令字节。长度上限与协议层同一个常量。
bool ReadPasswordFromStdin(std::string* password) {
  std::uint8_t size_bytes[4] = {0, 0, 0, 0};
  DWORD read = 0;
  if (!::ReadFile(::GetStdHandle(STD_INPUT_HANDLE), size_bytes, 4, &read, nullptr) || read != 4) {
    return false;
  }
  const std::uint32_t size = static_cast<std::uint32_t>(size_bytes[0]) |
                             (static_cast<std::uint32_t>(size_bytes[1]) << 8) |
                             (static_cast<std::uint32_t>(size_bytes[2]) << 16) |
                             (static_cast<std::uint32_t>(size_bytes[3]) << 24);
  Zeroize(size_bytes, sizeof(size_bytes));
  if (size == 0 || size > kMaxPasswordBytes) {
    return false;
  }
  std::string buffer(size, '\0');
  if (!::ReadFile(::GetStdHandle(STD_INPUT_HANDLE), buffer.data(), size, &read, nullptr) ||
      read != size) {
    ZeroizeString(&buffer);
    return false;
  }
  *password = buffer;
  ZeroizeString(&buffer);
  return true;
}

bool SendInputs(INPUT* inputs, UINT count) {
  const UINT sent = ::SendInput(count, inputs, sizeof(INPUT));
  const bool ok = sent == count;
  // INPUT 里可能逐字符带着口令码元：发完立刻清零，不等作用域结束（异常路径也要覆盖）。
  Zeroize(inputs, sizeof(INPUT) * count);
  return ok;
}

bool TapEnter(std::string* detail) {
  INPUT inputs[2]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_RETURN;
  inputs[1] = inputs[0];
  inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
  if (!SendInputs(inputs, 2)) {
    *detail = detail::Win32Text("SendInput(Enter) 未生效", ::GetLastError());
    return false;
  }
  return true;
}

// 口令以 KEYEVENTF_UNICODE 逐码元输入。与 win_media 的文本注入同一条口径：
//   扫描码注入产生的是 VK_PACKET，对话框里的编辑框拿不到 WM_CHAR，密码框根本不会出现字符；
//   只有 UNICODE 注入能让登录界面把口令收进编辑框。
bool TypePassword(const std::string& utf8, std::string* detail) {
  const int units = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), nullptr, 0);
  if (units <= 0) {
    *detail = "口令不是合法 UTF-8";
    return false;
  }
  std::vector<wchar_t> wide(static_cast<std::size_t>(units), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                        wide.data(), units);
  INPUT batch[kInputBatch]{};
  UINT count = 0;
  for (int index = 0; index < units; ++index) {
    batch[count].type = INPUT_KEYBOARD;
    batch[count].ki.wVk = 0;
    batch[count].ki.wScan = static_cast<WORD>(wide[static_cast<std::size_t>(index)]);
    batch[count].ki.dwFlags = KEYEVENTF_UNICODE;
    ++count;
    batch[count] = batch[count - 1];
    batch[count].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    ++count;
    if (count + 2 > kInputBatch) {
      if (!SendInputs(batch, count)) {
        Zeroize(wide.data(), wide.size() * sizeof(wchar_t));
        *detail = detail::Win32Text("SendInput(口令) 未生效", ::GetLastError());
        return false;
      }
      count = 0;
    }
  }
  Zeroize(wide.data(), wide.size() * sizeof(wchar_t));
  if (count > 0 && !SendInputs(batch, count)) {
    *detail = detail::Win32Text("SendInput(口令尾部) 未生效", ::GetLastError());
    return false;
  }
  return true;
}

}  // namespace

bool IsSessionLocked(int session_id, bool* locked, std::string* detail) {
  if (locked == nullptr) {
    return false;
  }
  PWTSINFOEXW info = nullptr;
  DWORD bytes = 0;
  if (!::WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, static_cast<DWORD>(session_id),
                                     WTSSessionInfoEx, reinterpret_cast<LPWSTR*>(&info), &bytes)) {
    if (detail != nullptr) *detail = detail::Win32Text("WTSQuerySessionInformation(WTSSessionInfoEx) 失败", ::GetLastError());
    return false;
  }
  bool known = false;
  if (info != nullptr && info->Level == 1) {
    *locked = info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
    known = true;
  }
  if (info != nullptr) {
    ::WTSFreeMemory(info);
  }
  if (!known) {
    if (detail != nullptr) *detail = "会话锁状态不可读（WTSINFOEX 级别不是 1）";
    return false;
  }
  return true;
}

int RunUnlockHelper(int session_id) {
  if (session_id < 0) {
    LogHelper("缺少 --session");
    return kExitUnavailable;
  }
  std::string password;
  if (!ReadPasswordFromStdin(&password)) {
    LogHelper("口令读取失败");
    return kExitInternal;
  }
  // 口令在这个函数里只存在于 password 这一个变量；任何出口都必须先清零。
  struct Guard {
    std::string* value;
    ~Guard() { ZeroizeString(value); }
  } guard{&password};

  bool locked = false;
  std::string detail;
  if (!IsSessionLocked(session_id, &locked, &detail)) {
    LogHelper("锁状态不可读：" + detail);
    return kExitUnavailable;
  }
  if (!locked) {
    // **绝不**继续：此刻的活动桌面是用户自己的桌面，注入会把口令打给前台应用。
    LogHelper("会话未锁定，拒绝注入");
    return kExitNotLocked;
  }

  const HDESK desktop = ::OpenInputDesktop(0, FALSE, 0x000F01FFu);
  if (desktop == nullptr) {
    LogHelper(detail::Win32Text("OpenInputDesktop 失败", ::GetLastError()));
    return kExitUnavailable;
  }
  if (!::SetThreadDesktop(desktop)) {
    LogHelper(detail::Win32Text("SetThreadDesktop 失败", ::GetLastError()));
    ::CloseDesktop(desktop);
    return kExitUnavailable;
  }

  // 桌面名必须是 Winlogon：**能打开输入桌面**与会话"报告为锁定"两件事同时为真时，
  // 落点仍然可能不是登录框（UAC 安全桌面顶替、会话在两次查询之间切换）。
  // 这一条与 IsSessionLocked 是各自的证据，缺一条都可能把口令打进别人的窗口。
  {
    wchar_t name_buffer[128] = {};
    DWORD needed = 0;
    std::string desktop_name;
    if (::GetUserObjectInformationW(desktop, UOI_NAME, name_buffer, sizeof(name_buffer), &needed)) {
      desktop_name = Narrow(std::wstring(name_buffer));
    }
    if (!IsSecureDesktopName(desktop_name)) {
      LogHelper("活动桌面不是 Winlogon（而是 '" + (desktop_name.empty() ? "?" : desktop_name) +
                "'），拒绝注入");
      ::CloseDesktop(desktop);
      return kExitNotLocked;
    }
  }

  // 锁屏界面通常要先有一次输入才显示口令框。用 Enter 而不是空格/字母：
  // 口令框已聚焦时 Enter 不会往框里塞字符，而空格会被当成口令的一部分。
  if (!TapEnter(&detail)) {
    LogHelper(detail);
    return kExitUnavailable;
  }
  ::Sleep(kWakeSettleMs);

  if (!TypePassword(password, &detail)) {
    LogHelper(detail);
    return kExitUnavailable;
  }
  if (!TapEnter(&detail)) {
    LogHelper(detail);
    return kExitUnavailable;
  }

  // 等系统自己说「解锁了」：只有 WTSSessionInfoEx 这个权威源算数，画面/进程都可能是假象。
  const ULONGLONG deadline = ::GetTickCount64() + kUnlockWaitMs;
  while (::GetTickCount64() < deadline) {
    ::Sleep(kUnlockPollMs);
    bool now_locked = true;
    if (IsSessionLocked(session_id, &now_locked, &detail) && !now_locked) {
      LogHelper("解锁成功");
      return kExitOk;
    }
  }
  // 仍然锁着：口令被拒、或者输入根本没到达口令框——从安全桌面上区分不了这两者。
  // 如实报「被拒或未到达」，并且**不在服务里重试**（账户锁定策略会把重试变成灾难）。
  LogHelper("等待解锁超时（口令被拒或输入未到达口令框）");
  return kExitRejected;
}

// Launch a helper process into the target session (CreateProcessAsUser + TokenSessionId
// + explicit desktop). The command line never carries a password.
bool LaunchHelperProcess(int session_id, const HelperLaunch& plan, HANDLE std_in,
                         PROCESS_INFORMATION* process, std::string* detail) {
  if (process == nullptr || session_id < 0) {
    return false;
  }
  *process = PROCESS_INFORMATION{};
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE service_token = nullptr;
  HANDLE session_token = nullptr;
  bool launched = false;
  wchar_t detail_text[160] = L"";
  if (!::OpenProcessToken(::GetCurrentProcess(),
                          TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY |
                              TOKEN_ADJUST_SESSIONID,
                          &service_token)) {
    std::swprintf(detail_text, 160, L"OpenProcessToken err=%lu", ::GetLastError());
  } else if (!::DuplicateTokenEx(service_token, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation,
                                 TokenPrimary, &session_token)) {
    std::swprintf(detail_text, 160, L"DuplicateTokenEx err=%lu", ::GetLastError());
  } else {
    DWORD target = static_cast<DWORD>(session_id);
    if (!::SetTokenInformation(session_token, TokenSessionId, &target, sizeof(target))) {
      std::swprintf(detail_text, 160, L"SetTokenInformation err=%lu", ::GetLastError());
    } else {
      const std::wstring command = Widen(plan.command_line);
      std::wstring desktop = Widen(plan.desktop);
      STARTUPINFOW startup{};
      startup.cb = sizeof(startup);
      startup.dwFlags = STARTF_USESTDHANDLES;
      startup.lpDesktop = desktop.empty() ? nullptr : desktop.data();
      HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_EXISTING, 0,
                                 nullptr);
      startup.hStdInput = std_in != nullptr ? std_in : nul;
      startup.hStdOutput = nul;
      startup.hStdError = nul;
      std::vector<wchar_t> mutable_command(command.begin(), command.end());
      mutable_command.push_back(L'\0');
      const BOOL created = ::CreateProcessAsUserW(
          session_token, nullptr, mutable_command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
          nullptr, nullptr, &startup, process);
      if (!created) {
        std::swprintf(detail_text, 160, L"CreateProcessAsUser err=%lu", ::GetLastError());
      } else {
        launched = true;
      }
      if (nul != INVALID_HANDLE_VALUE && nul != nullptr) {
        ::CloseHandle(nul);
      }
    }
  }
  if (session_token != nullptr) ::CloseHandle(session_token);
  if (service_token != nullptr) ::CloseHandle(service_token);
  if (!launched && detail != nullptr) {
    *detail = Narrow(std::wstring(detail_text));
  }
  return launched;
}

// 服务侧：把助手投放到目标会话。口令经匿名管道传递，写完立刻清零并关闭写端。
int LaunchUnlockHelper(int session_id, const std::string& exe_path, const std::string& password,
                       std::uint32_t timeout_ms) {
  if (exe_path.empty() || password.empty()) {
    return -1;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE read_end = nullptr;
  HANDLE write_end = nullptr;
  if (!::CreatePipe(&read_end, &write_end, &attributes, 0)) {
    return -1;
  }
  // 只有子进程需要继承读端；写端留在服务里（子进程拿到写端就等于能往自己 stdin 里写）。
  if (!::SetHandleInformation(write_end, HANDLE_FLAG_INHERIT, 0)) {
    ::CloseHandle(read_end);
    ::CloseHandle(write_end);
    return -1;
  }

  const HelperLaunch plan = BuildHelperLaunch(exe_path, session_id);
  PROCESS_INFORMATION process{};
  std::string launch_detail;
  if (!LaunchHelperProcess(session_id, plan, read_end, &process, &launch_detail)) {
    ::CloseHandle(read_end);
    ::CloseHandle(write_end);
    return -1;
  }
  ::CloseHandle(read_end);
  read_end = nullptr;
  DWORD written = 0;
  std::vector<std::uint8_t> payload(4 + password.size());
  payload[0] = static_cast<std::uint8_t>(password.size() & 0xFF);
  payload[1] = static_cast<std::uint8_t>((password.size() >> 8) & 0xFF);
  payload[2] = 0;
  payload[3] = 0;
  for (std::size_t index = 0; index < password.size(); ++index) {
    payload[4 + index] = static_cast<std::uint8_t>(password[index]);
  }
  const bool wrote = ::WriteFile(write_end, payload.data(),
                                 static_cast<DWORD>(payload.size()), &written, nullptr) != FALSE &&
                     written == payload.size();
  Zeroize(payload.data(), payload.size());
  ::CloseHandle(write_end);
  int result = -1;
  if (wrote) {
    if (::WaitForSingleObject(process.hProcess, timeout_ms) == WAIT_OBJECT_0) {
      DWORD exit_code = 0;
      ::GetExitCodeProcess(process.hProcess, &exit_code);
      result = static_cast<int>(exit_code);
    } else {
      ::TerminateProcess(process.hProcess, 1);
      result = -2;
    }
  }
  ::CloseHandle(process.hThread);
  ::CloseHandle(process.hProcess);
  return result;
}

}  // namespace unlock
}  // namespace nycdesk
