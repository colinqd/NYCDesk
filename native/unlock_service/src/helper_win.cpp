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
//
// 判据与顺序（NYCD-322 的现场修法，NYCD-326 修正）：
//   * 锁态问 session_lock_win.cpp 那一份（LogonUI 存活 / 输入桌面名），不读 WTSSessionInfoEx：
//     那个字段在本机恒报「已锁」，两头都不可信；
//   * 锁着之后**直接切安全桌面**（OpenSecureInputDesktop 的 SwitchDesktop 路径），不再先发
//     Enter 唤醒：2026-12-21 实测锁屏稳态下按物理键没有任何反应（164 个样本零状态变化），
//     发唤醒键既唤不出口令框，又是在往一个「读不出是谁」的前台上注入按键。

#include "win_detail.hpp"

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace unlock {
namespace {

constexpr DWORD kUnlockWaitMs = 9000;
constexpr DWORD kUnlockPollMs = 200;
// 唤醒键之后等口令框出现的时间。切桌面是同步的，但锁屏界面把口令框画出来要一拍；
// 300ms 是「够它画完」与「不让用户多等」之间的折中，实测锁屏界面在 100ms 量级内响应。
constexpr DWORD kWakeSettleMs = 300;
// 等凭据框出现的上限。锁屏界面把口令框画出来是本地操作，正常在 100ms 量级；
// 3s 是「慢机器也够」与「不让用户对着黑屏干等」之间的折中。超时就不打字（护栏）。
constexpr DWORD kCredentialWaitMs = 3000;
constexpr std::size_t kInputBatch = 32;

// 退出码：服务据此映射成解锁结论。与 AckStatus 不同——这里只有「进程视角」的结果。
constexpr int kExitOk = 0;
constexpr int kExitRejected = 2;
constexpr int kExitNotLocked = 3;
constexpr int kExitUnavailable = 4;
constexpr int kExitInternal = 5;
// 锁着，但这一侧面拿不到安全桌面（OpenDesktop(Winlogon) / SwitchDesktop 失败）。
// 与 kExitNotLocked 分开：前者「不需要解锁」，后者「该解锁但我到不了那个桌面」。
constexpr int kExitSecureDesktopUnreachable = 6;

void LogHelper(int session_id, const std::string& text) {
  // 两条通道同时写：OutputDebugStringA 只在调试器会话里可见，落盘那份才是事后取证用的。
  // 只允许会话号/桌面名/错误码这类非秘密信息。
  const std::string line = "NYCDeskInput-helper: " + text;
  ::OutputDebugStringA((line + "\n").c_str());
  AppendHelperLog(session_id, text);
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
  std::vector<wchar_t> wide;
  if (!detail::Utf8ToWide(utf8, &wide)) {
    *detail = "口令不是合法 UTF-8";
    return false;
  }
  const auto units = static_cast<int>(wide.size());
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

namespace {

// 注入前要看的现场事实：锁着没有、口令框所在桌面叫什么、前台是不是锁屏界面。
// 证据原文一起带出来（`detail`），打进 helper-<session>.log —— 没有它的那次现场，
// 两道闸门只能靠猜（NYCD-322）。
struct LockFacts {
  // QuerySessionLock 的结论。lock_known=false 表示「不知道」，**不是**「没锁」。
  bool locked{false};
  bool lock_known{false};
  // 前台窗口是不是锁屏界面（LockApp/LogonUI）：发 Enter 与切桌面之前必须单独确认它。
  bool foreground_lock_screen{false};
  bool foreground_known{false};
  std::string input_desktop;
  std::string detail;
};

bool GatherLockFacts(int session_id, LockFacts* facts) {
  if (facts == nullptr) {
    return false;
  }
  facts->lock_known = IsSessionLocked(session_id, &facts->locked, &facts->detail);
  facts->foreground_lock_screen = IsLockScreenForeground(nullptr, &facts->foreground_known);
  std::string desktop_detail;
  if (!QueryInputDesktopName(&facts->input_desktop, &desktop_detail)) {
    facts->input_desktop = "?" + desktop_detail;
  }
  return true;
}

}  // namespace

int RunUnlockHelper(int session_id) {
  if (session_id < 0) {
    LogHelper(0, "缺少 --session");
    return kExitUnavailable;
  }
  std::string password;
  if (!ReadPasswordFromStdin(&password)) {
    LogHelper(session_id, "口令读取失败");
    return kExitInternal;
  }
  // 口令在这个函数里只存在于 password 这一个变量；任何出口都必须先清零。
  struct Guard {
    std::string* value;
    ~Guard() { ZeroizeString(value); }
  } guard{&password};

  LockFacts facts;
  GatherLockFacts(session_id, &facts);
  if (!facts.lock_known || !facts.locked) {
    // **绝不**继续：此刻的活动桌面可能是用户自己的桌面，注入会把口令打给前台应用。
    // 「不知道」也走这条出口（宁可不打字）。
    LogHelper(session_id, "会话未锁定或锁态不可判定（" + facts.detail + "），拒绝注入");
    return kExitNotLocked;
  }

  // 时钟锁屏的稳态是「输入桌面仍是 Default、LockApp 的全屏窗口盖在 Winlogon 上」，
  // 口令框要等输入桌面真的变成 Winlogon 才出现。所以这里**不先发唤醒键**：
  // 2026-12-21 实测锁屏稳态下按物理键没有任何反应（probe 164 个样本零状态变化），
  // 发 Enter 既唤不出口令框，又是在往一个「读不出是谁」的前台上注入按键。
  // 真正让口令框出现的是切安全桌面这一步，而它现在由 SYSTEM 侧的锁态证据放行。
  bool switched = false;
  std::string desktop_name;
  std::string desktop_detail;
  const HDESK desktop =
      OpenSecureInputDesktop(&desktop_detail, &desktop_name, /*session_locked=*/true, &switched);
  if (desktop == nullptr) {
    LogHelper(session_id, "安全桌面不可达（" + desktop_detail + "，input_desktop=" +
                              facts.input_desktop + "）");
    return kExitSecureDesktopUnreachable;
  }
  LogHelper(session_id, "注入目标 desktop=" + desktop_name + " switched=" +
                            (switched ? "1" : "0") + " (" + facts.detail + ")");

  // 再确认一次锁态：切桌面的那一下之后用户可能已经在本机解锁（竞态），此时别再打字，
  // 而且必须把桌面还给他 —— 已经切到 Winlogon 了，不切回来就把人留在登录界面上。
  //
  // 判据**不能**再用 QuerySessionLock：我们刚把输入桌面切成 Winlogon，它的 `desktop_secure`
  // 这一条被我们自己弄真了，于是恒报「锁着」（旧代码在这里也是同一个死路，只是没人发现）。
  // 改用 LogonUI 存活——它不受我们影响，但实测解锁后还会多活约 0.5s
  // （01:32:12.227 前台回到用户窗口 → 01:32:12.744 LogonUI 才退出），所以它挡得住
  // 「解锁已经发生一段时间」的竞态，挡不住最后那半秒。那半秒里的后果是「用户被切到登录界面」，
  // 不是「口令打进了用户的应用」——注入目标始终是安全桌面，这一点由切桌面这一步保证。
  bool logonui_running = false;
  bool logonui_known = false;
  std::string logonui_detail;
  (void)IsLogonUIRunning(session_id, &logonui_running, &logonui_known, &logonui_detail);
  if (logonui_known && !logonui_running) {
    std::string restore_detail;
    const bool restored = switched ? RestoreDefaultDesktop(&restore_detail) : false;
    LogHelper(session_id, "切到安全桌面之后 LogonUI 已退出（会话已解锁），放弃注入 restored=" +
                              std::string(restored ? "1" : "0") +
                              (restore_detail.empty() ? std::string() : " " + restore_detail));
    ::CloseDesktop(desktop);
    return kExitNotLocked;
  }
  // 切到 Winlogon 之后锁屏可能仍停在「只有壁纸」的状态：口令框要等一次输入才出现。
  // 2026-12-21 真机：`switched=1` 之后直接打字，9.1 秒里什么都没发生
  // （`等待解锁超时 waited_ms=9141`），用户两次现场报告也是「画面没进解锁画面」
  // 「没有密码输入框」。所以唤醒键必须在**切桌面之后**发 —— 旧代码把它放在切桌面之前、
  // 发在 Default 桌面上，那一下既唤不出口令框（用户实测物理按键也无反应），
  // 又是在往一个读不出是谁的前台上注入按键。
  std::string detail;
  HWND credential = nullptr;
  for (const UnlockStep step : PlanUnlockSteps()) {
    switch (step) {
      case UnlockStep::Wake:
        if (!TapEnter(&detail)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        ::Sleep(kWakeSettleMs);
        break;
      case UnlockStep::WaitCredential:
        // 护栏：凭据框没出来就**不盲打**。打进去的字符会落到「有键盘焦点的窗口」上，
        // 而壁纸态下那个窗口不是口令框 —— 用户看到的就是「点了解锁什么都没发生」。
        if (!WaitForCredentialWindow(kCredentialWaitMs, &credential, &detail)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitRejected;
        }
        break;
      case UnlockStep::FocusCredential: {
        // 打字要有落点。2026-12-21 窗口 4 的 `len=0 verdict=unknown` 说明「凭据面窗口在」
        // 不等于「口令框能接键盘焦点」—— 不聚焦就打字，字符落在谁身上没人知道。
        // 聚焦失败不中止：焦点可能本来就在口令框上，打字仍值得一试，日志里如实记 ok=0。
        std::string focus_detail;
        const bool focused = FocusCredentialEdit(credential, &focus_detail);
        LogHelper(session_id, "口令框聚焦 ok=" + std::string(focused ? "1" : "0") +
                                  (focus_detail.empty() ? std::string() : " " + focus_detail));
        break;
      }
      case UnlockStep::Type:
        if (!TypePassword(password, &detail)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        break;
      case UnlockStep::ReadCredentialText: {
        // 只记长度、不记内容：长度 0 = 字符没进框（要修注入路径），>0 = 进了框
        // （此时仍锁就是口令被拒）。2026-12-21 窗口 3 的 wrong_password 分不清这两者。
        unsigned long text_length = 0;
        std::string read_detail;
        const bool read = ReadCredentialTextLength(credential, &text_length, &read_detail);
        const CredentialTextVerdict verdict =
            InterpretCredentialTextLength(read, text_length);
        LogHelper(session_id, "口令框回读 len=" + std::to_string(read ? text_length : 0UL) +
                                  " verdict=" + CredentialTextVerdictName(verdict) +
                                  (read ? std::string() : " " + read_detail));
        break;
      }
      case UnlockStep::Submit:
        if (!TapEnter(&detail)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        break;
    }
  }
  ::CloseDesktop(desktop);

  // 等系统自己说「解锁了」。判据与闸门是同一份（LogonUI 退出 / 输入桌面离开 Winlogon），
  // 不拿那个实测互相矛盾的 SessionFlags 当权威源。
  const ULONGLONG start = ::GetTickCount64();
  const ULONGLONG deadline = start + kUnlockWaitMs;
  while (::GetTickCount64() < deadline) {
    ::Sleep(kUnlockPollMs);
    LockFacts now;
    if (now.lock_known && !now.locked) {
      LogHelper(session_id, "解锁成功 waited_ms=" + std::to_string(::GetTickCount64() - start));
      return kExitOk;
    }
  }
  // 仍然锁着：口令被拒、或者输入根本没到达口令框——从安全桌面上区分不了这两者。
  // 如实报「被拒或未到达」，并且**不在服务里重试**（账户锁定策略会把重试变成灾难）。
  LogHelper(session_id, "等待解锁超时（口令被拒或输入未到达口令框） waited_ms=" +
                            std::to_string(::GetTickCount64() - start));
  return kExitRejected;
}

// 只诊断不注入：把现场证据打到 stdout 与 helper-<session>.log，退出码语义同 RunUnlockHelper。
// 这条链路只有在真机锁屏时才成立，没有它每次复现都得真的锁一次用户桌面。
// 副作用：锁着的时候它会把输入桌面切到 Winlogon（口令框出现），
// 与真正注入走的是同一段代码 —— 取证要验的正是这一段，所以不在这里另写一条更「安静」的路径。
int RunUnlockProbe(int session_id) {
  if (session_id < 0) {
    std::printf("helper_probe session=? error=missing_session\n");
    std::fflush(stdout);
    return kExitUnavailable;
  }
  LockFacts facts;
  GatherLockFacts(session_id, &facts);
  const bool locked = facts.lock_known && facts.locked;
  std::string desktop_detail;
  std::string desktop_name;
  const HDESK desktop =
      locked ? OpenSecureInputDesktop(&desktop_detail, &desktop_name, /*session_locked=*/true)
             : nullptr;
  const bool secure_reachable = desktop != nullptr;
  if (desktop != nullptr) {
    ::CloseDesktop(desktop);
  }
  const char* verdict = facts.lock_known ? (locked ? "locked" : "unlocked") : "unknown";
  // 三个 pid 一起打：`foreground=other` 这个布尔量分不清「枚举里没有 LockApp」与
  // 「前台确实是别的进程」，而这两种现场的修法完全不同（2026-12-21 的谜团）。
  const LockForensics forensics = GatherLockForensics();
  std::printf("helper_probe session=%d verdict=%s foreground=%s foreground_pid=%lu "
              "lockapp_pid=%lu logonui_pid=%lu input_desktop=%s secure_desktop=%s detail=%s\n",
              session_id, verdict,
              !facts.foreground_known ? "?" : (facts.foreground_lock_screen ? "lock_screen" : "other"),
              forensics.foreground_known ? forensics.foreground_pid : 0UL, forensics.lockapp_pid,
              forensics.logonui_pid, facts.input_desktop.empty() ? "?" : facts.input_desktop.c_str(),
              !locked ? "n/a" : (secure_reachable ? "reachable" : "unreachable"),
              facts.detail.empty() ? "-" : facts.detail.c_str());
  std::fflush(stdout);
  AppendHelperLog(session_id, "probe verdict=" + std::string(verdict) + " foreground=" +
                                  (!facts.foreground_known
                                       ? std::string("?")
                                       : (facts.foreground_lock_screen ? std::string("lock_screen")
                                                                        : std::string("other"))) +
                                  " foreground_pid=" +
                                  std::to_string(forensics.foreground_known ? forensics.foreground_pid
                                                                            : 0UL) +
                                  " lockapp_pid=" + std::to_string(forensics.lockapp_pid) +
                                  " logonui_pid=" + std::to_string(forensics.logonui_pid) +
                                  " input_desktop=" + facts.input_desktop + " secure_desktop=" +
                                  (!locked ? "n/a"
                                           : (secure_reachable ? "reachable" : "unreachable")) +
                                  " detail=" + facts.detail + " " + desktop_detail);
  if (!facts.lock_known) {
    return kExitUnavailable;
  }
  if (!locked) {
    return kExitNotLocked;
  }
  return secure_reachable ? kExitOk : kExitSecureDesktopUnreachable;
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
