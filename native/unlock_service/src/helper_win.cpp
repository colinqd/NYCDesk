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
//   * 锁着之后打开/绑到安全桌面（OpenSecureInputDesktop：已在 Winlogon 直接绑；幕布态掀幕布
//     等系统自己切，**绝不自己 SwitchDesktop**），不再先发 Enter 唤醒：2026-12-21 实测锁屏
//     稳态下按物理键没有任何反应（164 个样本零状态变化），发唤醒键既唤不出口令框，又是在往
//     一个「读不出是谁」的前台上注入按键。

#include "win_detail.hpp"
#include "helper_internal.hpp"

#include "nycdesk/unlock/bounded_call.hpp"
#include "nycdesk/unlock/box_region.hpp"
#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/credential_stage.hpp"
#include "nycdesk/unlock/lock_share_reader_win.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/common/redact.hpp"
#include "nycdesk/unlock/desktop_dup.hpp"
#include "nycdesk/unlock/secure_capture.hpp"
#include "nycdesk/unlock/secure_window_win.hpp"
#include "nycdesk/unlock/type_keys_win.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/unlock/protocol.hpp"


namespace nycdesk {
namespace unlock {
using namespace helper_detail;

namespace {

// 进度心跳：任何一行日志都算「还在动」。硬看门狗线程读它判「卡住」。
// 为什么用日志当进度：这一条链路上每一步都会打日志，而**卡住**恰恰是「一行都不打」。
std::atomic<std::uint64_t> g_progress_ms{0};

}  // namespace

namespace helper_detail {

void LogHelper(int session_id, const std::string& text) {
  // 两条通道同时写：OutputDebugStringA 只在调试器会话里可见，落盘那份才是事后取证用的。
  // 只允许会话号/桌面名/错误码这类非秘密信息。
  g_progress_ms.store(::GetTickCount64());
  const std::string line = "NYCDeskInput-helper: " + text;
  ::OutputDebugStringA((line + "\n").c_str());
  AppendHelperLog(session_id, text);
}

// 硬看门狗：助手进入安全桌面之后，超过窗口没有任何进度就**强制**把桌面切回 Default 并退出。
//
// 为什么必须有它：RAII 守卫只在函数返回时跑，而**函数卡住时守卫永远不跑** ——
// 「所有退出路径都切回 Default」这个承诺在「卡住」这条路径上根本不成立，而卡住恰恰是
// 最需要它的时候（2026-12-22 14:42 现场：助手推进完凭据面之后 5 分钟零输出，
// 进程还在，桌面停在 Winlogon，用户黑屏）。
//
// 用 `_exit` 而不是 `return`：卡住的那条线程可能正抱着某个锁，走正常析构会再卡一次。
void StartStallWatchdog(int session_id, std::uint32_t stall_ms) {
  std::thread([session_id, stall_ms]() {
    while (true) {
      ::Sleep(1000);
      const std::uint64_t last = g_progress_ms.load();
      const std::uint64_t now = ::GetTickCount64();
      if (last == 0 || now - last < stall_ms) {
        continue;
      }
      AppendHelperLog(session_id, "助手停滞 ms=" + std::to_string(now - last) +
                                      " 强制恢复桌面并退出");
      for (int attempt = 0; attempt < 10; ++attempt) {
        std::string detail;
        if (RestoreDefaultDesktop(&detail)) {
          AppendHelperLog(session_id, "桌面恢复 desktop=Default attempt=" +
                                          std::to_string(attempt + 1) + " ok=1");
          break;
        }
        AppendHelperLog(session_id, "桌面恢复 desktop=Default attempt=" +
                                        std::to_string(attempt + 1) + " ok=0 err=" + detail);
        ::Sleep(500);
      }
      ::_exit(kExitUnavailable);
    }
  }).detach();
}

// 共享帧读取器：安全桌面上 DDA 独占、PrintWindow/BitBlt 全黑，所以「这一屏长什么样」
// 只能问共享助手（见 lock_share_reader_win.hpp 的理由）。令牌由服务在投放本进程时带过来。
LockShareFrameReader g_share_reader;

}  // namespace helper_detail

namespace {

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

int RunUnlockHelper(int session_id, const std::string& share_token) {
  if (session_id < 0) {
    LogHelper(0, "缺少 --session");
    return kExitUnavailable;
  }
  std::string password;
  if (!ReadPasswordFromStdin(&password)) {
    LogHelper(session_id, "口令读取失败");
    return kExitInternal;
  }
  // 口令在每一跳只记长度：现场「手动打字能解锁、解锁按钮报密码错误」说明注入这条路上
  // 某一跳把字符串弄坏了（截断/编码转换），长度先变。指纹（sha8 / 扫描码）已删——
  // 可还原/可比对的派生值不进日志（NYCD-352 F-01，见 nycdesk/common/redact.hpp）。
  {
    // 与日志语句分行：明文变量不与任何会打印的行共处一句（门禁也按这个结构判）。
    const std::string hop = RedactedLengthTag(password);
    LogHelper(session_id, "pwd_hop=helper " + hop);
  }
  // 打开共享帧：安全桌面上自己采不到画面（DDA 独占 + PrintWindow 全黑），
  // 所以「凭据面状态」与 `landed` 两个判据都靠共享助手那一帧。
  if (!share_token.empty()) {
    std::string reader_detail;
    if (g_share_reader.Open(share_token, &reader_detail)) {
      LogHelper(session_id, "共享帧 已打开 token=" + share_token.substr(0, 8));
    } else {
      LogHelper(session_id, "共享帧 打开失败 " + reader_detail);
    }
  } else {
    LogHelper(session_id, "共享帧 无令牌（此刻没有锁屏共享），probe 会报 unavailable");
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
  // 这条路径**永远不由我们切桌面**（见 `OpenSecureInputDesktop` 里的注释），所以这里恒为
  // false。保留这个变量只为让日志与 `DesktopGuard` 的判据读起来还是原来那个形状。
  const bool switched = false;
  std::string desktop_name;
  std::string desktop_detail;
  HDESK desktop =
      OpenSecureInputDesktop(&desktop_detail, &desktop_name, /*session_locked=*/true);
  if (desktop == nullptr) {
    LogHelper(session_id, "安全桌面不可达（" + desktop_detail + "，input_desktop=" +
                              facts.input_desktop + "）");
    return kExitSecureDesktopUnreachable;
  }
  LogHelper(session_id, "注入目标 desktop=" + desktop_name + " switched=" +
                            (switched ? "1" : "0") + " (" + facts.detail + ")");

  // 退出守卫：**所有出口**都要把输入桌面切回 Default。
  //
  // 2026-12-22 P0：助手把会话的输入桌面切到 Winlogon，解锁成功之后 LogonUI 退出，
  // 那张桌面就空了 —— 用户看到的是**黑屏**，只能 Ctrl+Alt+Del 才回得来。
  // 比解锁不通更严重，所以用 RAII 覆盖正常返回、提前 return、异常退出三条路。
  struct DesktopGuard {
    int session_id;
    bool armed;
    ~DesktopGuard() {
      if (!armed) {
        return;
      }
      // **只在会话真的解锁之后才切回 Default**。
      //
      // 2026-12-22 17:10 现场：`switched=0`（本来就在 Winlogon）→ 解锁成功 → 守卫没武装
      // → 桌面停在 Winlogon → 黑屏 2 分多钟。所以 `armed` 不能只看 `switched`：
      // 「本来就在安全桌面上」同样需要恢复，解锁后 LogonUI 一退出那张桌面就空了。
      //
      // 但也不能无条件切：锁屏态下 `SwitchDesktop(Default)` 必然失败，而且会把用户正在
      // 输的口令界面弄没。判据用「LogonUI 不在」（不受我们自己切桌面影响）。
      //
      // **不能试一次就放弃**：失败之后桌面就永远停在 Winlogon 上，用户回来看到黑屏
      // （2026-12-22 现场 `桌面恢复 ok=0 SwitchDesktop(Default) 失败 (win32=183)`，
      // 之后连探针都打不开输入桌面）。每 500ms 重试一次，最多 30 秒 ——
      // 助手进程本身最多活 9 秒等解锁，30 秒的预算足够覆盖「解锁刚发生、系统正在切桌面」。
      const ULONGLONG deadline = ::GetTickCount64() + 30000;
      std::uint32_t attempt = 0;
      while (true) {
        bool logonui_running = false;
        bool logonui_known = false;
        std::string logonui_detail;
        (void)IsLogonUIRunning(session_id, &logonui_running, &logonui_known, &logonui_detail);
        if (!logonui_known || logonui_running) {
          LogHelper(session_id, "桌面恢复 跳过 reason=still_locked logonui=" +
                                    std::string(logonui_running ? "1" : "0") +
                                    " known=" + std::string(logonui_known ? "1" : "0"));
          return;
        }
        ++attempt;
        std::string detail;
        const bool ok = RestoreDefaultDesktop(&detail);
        LogHelper(session_id, "桌面恢复 desktop=Default attempt=" + std::to_string(attempt) +
                                  " ok=" + (ok ? "1" : "0") +
                                  (ok ? std::string() : " err=" + detail));
        if (ok) {
          return;
        }
        if (::GetTickCount64() >= deadline) {
          LogHelper(session_id, "桌面恢复 failed retry_forever=1 " + detail);
          return;
        }
        ::Sleep(500);
      }
    }
  } desktop_guard{session_id, switched || IsSecureDesktopName(desktop_name)};

  // 硬看门狗：RAII 守卫只在函数返回时跑，**函数卡住时它永远不跑** —— 而卡住恰恰是最需要
  // 把桌面还回去的时候（2026-12-22 14:42：推进完凭据面之后 5 分钟零输出，桌面停在 Winlogon）。
  // 所以除了「所有出口都切回 Default」，还要有一条不依赖函数返回的兜底。
  StartStallWatchdog(session_id, kStallWatchdogMs);

  // **切过桌面之后必须等它真的画出内容**，这是本批最硬的一条真机规律：
  //
  //   四次 `switched=0`（本来就在 Winlogon）→ 全部 `stage=error` + `landed=1 changed_px=413`
  //   四次 `switched=1`（从 Default 切过去）  → 全部 `stage=unknown` + `landed=0 changed_px=0`
  //
  // 而且 11:41 那一轮是**同一个锁屏会话里的两次尝试**：21.148 `switched=1` 采帧直接失败，
  // 37.465 `switched=0` 就 `landed=1`。所以问题不在锁态，在「刚切过去的那一下」——
  // `SwitchDesktop(Winlogon)` 之后 LogonUI 要过一会儿才把登录界面画出来，在那之前
  // `PrintWindow` 画出来的是纯黑（15:59 的 `unlock_pre` spread=2.09）。
  //
  // 等不到也继续（盲打至少还有机会），但日志必须留下「等了多久、最后一帧多黑」——
  // 那个数字就是下一次调这个上限的依据。
  if (switched) {
    const ULONGLONG render_start = ::GetTickCount64();
    const ULONGLONG render_deadline = render_start + kSecureDesktopRenderWaitMs;
    std::uint32_t render_attempts = 0;
    double last_spread = 0.0;
    // `spread_max` 是判断「LogonUI 到底有没有在渲染」的唯一依据：
    //   * 一直是 2 左右 → LogonUI 根本没画（不是等得不够），要查更上游；
    //   * 在涨但没到 3.0 → 阈值定高了。
    // 只打最后一帧的话，这两种情况在日志里长得一样。
    double spread_max = 0.0;
    while (true) {
      ++render_attempts;
      std::vector<std::uint32_t> probe_frame;
      std::uint32_t probe_w = 0;
      std::uint32_t probe_h = 0;
      std::string probe_detail;
      if (CaptureSecureDesktopFrame(&probe_frame, &probe_w, &probe_h, &probe_detail)) {
        last_spread = MeasureFrameSpread(probe_frame.data(), probe_w, probe_h, 4096);
        if (last_spread > spread_max) {
          spread_max = last_spread;
        }
        if (FrameUsableAsBaseline(probe_frame.data(), probe_w, probe_h, kBaselineMinSpread)) {
          LogHelper(session_id, "安全桌面渲染 waited_ms=" +
                                    std::to_string(::GetTickCount64() - render_start) +
                                    " attempts=" + std::to_string(render_attempts) +
                                    " spread=" + std::to_string(last_spread) +
                                    " spread_max=" + std::to_string(spread_max));
          break;
        }
      }
      if (::GetTickCount64() >= render_deadline) {
        LogHelper(session_id, "安全桌面未出画面 waited_ms=" +
                                  std::to_string(::GetTickCount64() - render_start) +
                                  " attempts=" + std::to_string(render_attempts) +
                                  " spread=" + std::to_string(last_spread) +
                                  " spread_max=" + std::to_string(spread_max) + "（继续盲打）");
        break;
      }
      ::Sleep(kSecureDesktopRenderPollMs);
    }
  }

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
    // 桌面由上面的 DesktopGuard 统一切回（所有出口都要覆盖，见那里的理由）。
    LogHelper(session_id, "切到安全桌面之后 LogonUI 已退出（会话已解锁），放弃注入");
    ::CloseDesktop(desktop);
    return kExitNotLocked;
  }
  // 切到 Winlogon 之后锁屏可能仍停在「只有壁纸」的状态：口令框要等一次输入才出现。
  // 2026-12-21 真机：`switched=1` 之后直接打字，9.1 秒里什么都没发生
  // （`等待解锁超时 waited_ms=9141`），用户两次现场报告也是「画面没进解锁画面」
  // 「没有密码输入框」。所以唤醒键必须在**切桌面之后**发 —— 旧代码把它放在切桌面之前、
  // 发在 Default 桌面上，那一下既唤不出口令框（用户实测物理按键也无反应），
  // 又是在往一个读不出是谁的前台上注入按键。
  // 窗口树必须在**注入助手**里打：它是唯一确定在安全桌面上的进程（共享助手会跟去
  // Default，那时打出来的是普通桌面的窗口）。LogonUI 的密码框是 DirectUI 自绘，
  // UIA 必然全不命中 —— 这张表是定位密码框、决定点哪里的唯一依据。
  {
    const HWND logonui = FindLogonUIWindow();
    LogHelper(session_id, "logonui_window found=" + std::string(logonui != nullptr ? "1" : "0"));
    ::SetLastError(0);
    LogHelper(session_id, "child_enum begin hwnd=" + std::to_string(reinterpret_cast<std::uintptr_t>(logonui)));
    const std::vector<WindowInfo> children = EnumerateChildWindows(logonui, 32);
    LogHelper(session_id, "child_enum end count=" + std::to_string(children.size()) +
                              " err=" + std::to_string(::GetLastError()));
    for (const WindowInfo& window : children) {
      LogHelper(session_id, "logonui_child " + DescribeWindow(window));
    }
    // 子窗口一条都没有时枚举**顶层**窗口：登录界面的密码框可能是独立顶层窗口
    // （XAML 岛），不是 LogonUI 窗口的子窗口（2026-12-21 窗口 7g 实测 count=0）。
    if (children.empty()) {
      const std::vector<WindowInfo> tops = EnumerateTopLevelWindows(48);
      LogHelper(session_id, "desktop_window count=" + std::to_string(tops.size()));
      for (const WindowInfo& window : tops) {
        LogHelper(session_id, "desktop_window " + DescribeWindow(window));
      }
    }
  }

  std::string detail;
  HWND credential = nullptr;
  for (const UnlockStep step : PlanUnlockSteps()) {
    // 每一步之前确认「线程桌面 == 当前输入桌面且是安全桌面」：锁屏瞬间输入桌面会在
    // Default 与 Winlogon 之间来回切（见 EnsureSecureInputDesktop 的理由）。
    {
      std::string sync_detail;
      if (!EnsureSecureInputDesktop(&desktop, session_id, &sync_detail)) {
        LogHelper(session_id, "安全桌面未就绪（" + sync_detail + "）");
        ::CloseDesktop(desktop);
        bool step_logonui_running = false;
        bool step_logonui_known = false;
        (void)IsLogonUIRunning(session_id, &step_logonui_running, &step_logonui_known, nullptr);
        return step_logonui_known && !step_logonui_running ? kExitNotLocked
                                                           : kExitSecureDesktopUnreachable;
      }
    }
    switch (step) {
      case UnlockStep::Activate: {
        // 安全桌面上 GetForegroundWindow 返回空，SendInput 没有落点：先把 LogonUI 的
        // 登录窗口激活，后面的 Wake/Type 才有地方可落。
        std::string scan_detail;
        const bool found = WaitForCredentialWindow(0, &credential, &scan_detail);
        std::string activate_detail;
        const bool activated = found && ActivateCredentialWindow(credential, &activate_detail);
        LogHelper(session_id, "凭据面激活 ok=" + std::string(activated ? "1" : "0") +
                                  " found=" + std::string(found ? "1" : "0") +
                                  (activated ? std::string()
                                             : " " + (found ? activate_detail : scan_detail)));
        // 激活失败不中止：Wake 仍可能把幕布掀开，打字仍可能落到某个窗口上。
        break;
      }
      case UnlockStep::Wake: {
        if (credential == nullptr || !::IsWindow(credential)) {
          std::string rescan_detail;
          const bool refound = WaitForCredentialWindow(0, &credential, &rescan_detail);
          LogHelper(session_id, "凭据面重找 ok=" + std::string(refound ? "1" : "0") +
                                    (refound ? std::string() : " " + rescan_detail));
        }
        if (!TapEnter(&desktop, session_id, &detail)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        ::Sleep(kWakeSettleMs);
        // **先清空再点**：框里可能有用户通过远程控制敲进去、还没提交的残留字符，而点一下
        // 会把它们提交出去。2026-12-22 现场：用户 15:17:09–16 在锁屏上敲了 8 个事件，
        // 助手 15:17:25 点几何中心 → 385ms 后 `凭据面状态 stage=error` → 用户先看到
        // 「密码不正确」再看到「解锁成功」。清空放在点击之前，那一下提交的就是空框。
        std::string pre_clear_detail;
        const bool pre_cleared = ClearCredentialBox(&desktop, session_id, &pre_clear_detail);
        LogHelper(session_id, std::string("口令框预清空 ok=") + (pre_cleared ? "1" : "0") +
                                  (pre_cleared ? std::string() : " " + pre_clear_detail));
        // 幕布掀开之后再点一下凭据面：Activate 只保证窗口被激活，不保证**口令框**
        // 拿到键盘焦点。用户手动操作时也是「点一下才出密码框」。
        std::string click_detail;
        const bool clicked = ClickCredentialCenter(credential, &desktop, session_id, &click_detail);
        LogHelper(session_id, "凭据面点击 ok=" + std::string(clicked ? "1" : "0") +
                                  (clicked ? std::string() : " " + click_detail));
        ::Sleep(kWakeSettleMs);
        break;
      }

      case UnlockStep::Type: {
        // 桌面核对（2026-12-22 的矛盾：焦点判定说对、probe=1，但 landed=0 changed_px=0）。
        // SendInput 只落在**本线程所在桌面**的焦点窗口上；三个名字不一致，字符就发给了
        // 一张没有窗口的桌面 —— 那正是「框在、焦点对、却一个字都没进去」的形态。
        {
          const std::string thread_desktop =
              detail::DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
          const HDESK input_desktop_handle = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
          const std::string input_desktop = detail::DesktopNameOf(input_desktop_handle);
          if (input_desktop_handle != nullptr) {
            ::CloseDesktop(input_desktop_handle);
          }
          const std::string credential_desktop = DesktopOfWindow(credential);
          const bool match = !thread_desktop.empty() && thread_desktop == credential_desktop;
          // 只比桌面名会漏掉一类：**同名桌面在两个会话里各有一份**。会话号不同时
          // `SendInput` 到不了对方（2026-12-22 的 `match=1` 与 `landed=0` 同时成立）。
          DWORD thread_session = 0xFFFFFFFF;
          ::ProcessIdToSessionId(::GetCurrentProcessId(), &thread_session);
          DWORD credential_session = 0xFFFFFFFF;
          DWORD credential_pid = 0;
          ::GetWindowThreadProcessId(credential, &credential_pid);
          if (credential_pid != 0) {
            ::ProcessIdToSessionId(credential_pid, &credential_session);
          }
          const bool session_match = thread_session == credential_session;
          LogHelper(session_id, "桌面核对 thread_desktop=" + thread_desktop +
                                    " input_desktop=" + input_desktop +
                                    " credential_desktop=" + credential_desktop +
                                    " match=" + (match ? "1" : "0") +
                                    " thread_session=" + std::to_string(thread_session) +
                                    " credential_session=" +
                                    std::to_string(credential_session) +
                                    " session_match=" + (session_match ? "1" : "0"));
        }
        // 错误态必须先点掉：否则打字落在一个没有输入框的界面上（见 EnsurePasswordStage）。
        (void)EnsurePasswordStage(session_id, &desktop);
        std::string clear_detail;
        const bool cleared = ClearCredentialBox(&desktop, session_id, &clear_detail);
        LogHelper(session_id, std::string("口令框清空 ok=") + (cleared ? "1" : "0") +
                                  (cleared ? std::string() : " " + clear_detail));
        // 焦点不在凭据面里时先补一次点击：字符落在焦点窗口上，焦点错位时框里一个都不会有。
        if (!CredentialHasFocus(credential)) {
          std::string refocus_detail;
          const bool refocused =
              ClickCredentialCenter(credential, &desktop, session_id, &refocus_detail);
          LogHelper(session_id, "口令框焦点 补点击=" + std::string(refocused ? "1" : "0") +
                                    (refocused ? std::string() : " " + refocus_detail));
          ::Sleep(kWakeSettleMs);
        }
        LogHelper(session_id, "口令框焦点 in_credential=" +
                                  std::string(CredentialHasFocus(credential) ? "1" : "0"));
        BoxProbe probe;
        probe.Capture(credential);
        const HKL layout = CredentialLayout(credential);
        SendResult send{};
        if (!TypePassword(password, layout, /*force_unicode=*/false, &desktop, session_id,
                          &detail, &send)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        // `ret == events` = 系统收下了，是窗口忽略了它；`ret == 0` = 被系统挡在门外
        // （UIPI / 桌面 / BlockInput），`err` 说是哪一种。没有这一行只能继续猜。
        LogHelper(session_id, "口令注入 sendinput path=scancode ret=" +
                                  std::to_string(send.sent) +
                                  " err=" + std::to_string(send.error) +
                                  " events=" + std::to_string(send.count));
        // 与共享助手那条路（lock_helper_win.cpp 的 `注入对照 path=share`）并排可比：
        // 用户手动打字能落地，那条路一定用了某种能成功的方式，差异只在调用上下文。
        LogHelper(session_id, "注入对照 path=unlock api=SendInput ret=" +
                                  std::to_string(send.sent) +
                                  " err=" + std::to_string(send.error) +
                                  " events=" + std::to_string(send.count));
        int changed = 0;
        const bool landed = probe.Changed(&changed);
        // `probe=unavailable` 是「测不到」，不是「没落地」—— 两件事的修法完全不同，
        // 混成一个 `landed=0` 会让下一个人去查注入，而问题在采集。
        LogHelper(session_id, "口令注入 path=scancode landed=" +
                                  std::string(probe.ready ? (landed ? "1" : "0") : "?") +
                                  " changed_px=" + std::to_string(changed) +
                                  " probe=" + std::string(probe.ready ? "1" : "unavailable"));
        // 框里一个像素都没变 = 这条通道的字符没进框（DirectUI 自绘的框可能不认 VK_PACKET）。
        // 清空后换 UNICODE 再打一遍：两条通道的差别只有「框认不认 VK_PACKET」这一条。
        if (probe.ready && !landed) {
          std::string retry_clear;
          (void)ClearCredentialBox(&desktop, session_id, &retry_clear);
          SendResult retry_send{};
          if (!TypePassword(password, layout, /*force_unicode=*/true, &desktop, session_id,
                            &detail, &retry_send)) {
            LogHelper(session_id, detail);
            ::CloseDesktop(desktop);
            return kExitUnavailable;
          }
          LogHelper(session_id, "口令注入 sendinput path=unicode ret=" +
                                    std::to_string(retry_send.sent) +
                                    " err=" + std::to_string(retry_send.error) +
                                    " events=" + std::to_string(retry_send.count));
          int retry_changed = 0;
          const bool retry_landed = probe.Changed(&retry_changed);
          LogHelper(session_id, "口令注入 path=unicode landed=" +
                                    std::string(probe.ready ? (retry_landed ? "1" : "0") : "?") +
                                    " changed_px=" + std::to_string(retry_changed));
        }
        break;
      }
      case UnlockStep::Submit:
        if (!TapEnter(&desktop, session_id, &detail)) {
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
  ULONGLONG last_beat = start;
  while (::GetTickCount64() < deadline) {
    ::Sleep(kUnlockPollMs);
    // 每 2 秒打一行心跳：这段等待最长 9 秒且**一行都不打**，硬看门狗会把「正在正常等解锁」
    // 误判成「卡住」。心跳既让看门狗有依据，也让事后能看出「等到了第几秒」。
    if (::GetTickCount64() - last_beat >= 2000) {
      last_beat = ::GetTickCount64();
      LogHelper(session_id, "等待解锁 waited_ms=" + std::to_string(last_beat - start));
    }
    // 判据用 **LogonUI 存活**，不用 `IsSessionLocked`：我们刚把输入桌面切成 Winlogon，
    // 它那条 `desktop_secure` 被我们自己弄真了，于是恒报「锁着」（见上面 815 行那段）。
    //
    // 2026-12-22 的缺陷：这里原来写的是 `LockFacts now;` —— **默认构造、从没填过**，
    // 于是 `now.lock_known` 恒为 false，条件永远不成立。后果是「机器明明解锁了，
    // 助手 9 秒后报 wrong_password」：宿主据此判 `result=wrong_password`，
    // 自动解锁的学习钩子（只在 `Unlocked` 之后才写 Keystore）永远不触发 ——
    // `learned=false` 的真正原因就在这里，不是学习点挂错了路径。
    bool still_running = false;
    bool still_known = false;
    std::string still_detail;
    (void)IsLogonUIRunning(session_id, &still_running, &still_known, &still_detail);
    if (still_known && !still_running) {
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
  // 探针不再自己切桌面（`OpenSecureInputDesktop` 里那条 `SwitchDesktop` 已经删掉），
  // 所以这里没有「切了要切回来」这回事 —— 桌面是系统切的，系统会自己还回去。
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

  const HelperLaunch plan = BuildHelperLaunch(exe_path, session_id, CurrentLockShareToken());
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
