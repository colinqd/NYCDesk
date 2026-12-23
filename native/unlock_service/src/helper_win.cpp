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
#include "nycdesk/unlock/credential_stage.hpp"
#include "nycdesk/unlock/lock_share_reader_win.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/session/secret_fingerprint.hpp"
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
namespace {

constexpr DWORD kUnlockWaitMs = 9000;
constexpr DWORD kUnlockPollMs = 200;
// 唤醒键之后等口令框出现的时间。切桌面是同步的，但锁屏界面把口令框画出来要一拍；
// 300ms 是「够它画完」与「不让用户多等」之间的折中，实测锁屏界面在 100ms 量级内响应。
constexpr DWORD kWakeSettleMs = 300;
// 等凭据框出现的上限。锁屏界面把口令框画出来是本地操作，正常在 100ms 量级；
// 3s 是「慢机器也够」与「不让用户对着黑屏干等」之间的折中。超时就不打字（护栏）。
constexpr DWORD kCredentialWaitMs = 3000;
// PrintWindow 的上限。它是 `SendMessage(WM_PRINT)`，目标窗口不处理消息就永不返回；
// 安全桌面上的 LogonUI 在切换/解锁过程中正好会这样。5s 是「慢机器也画得完」与
// 「卡住时尽快走别的路」之间的折中。
constexpr DWORD kPrintWindowTimeoutMs = 5000;
// 基线帧的最小标准差。与宿主侧 `capture_black` 的 `spread < 3.0` 同一口径：
// 低于它就是一帧纯黑（2026-12-22 实测黑帧 spread=2.09 / 1.53，好帧 27.33）。
constexpr double kBaselineMinSpread = 3.0;
// 切到安全桌面之后等它真的画出内容的上限。刚切过去时 PrintWindow 会返回黑帧，
// 而黑帧既不能当基线、也说明口令框还没画出来 —— 盲打就是白打。
constexpr DWORD kSecureDesktopRenderWaitMs = 8000;
constexpr DWORD kSecureDesktopRenderPollMs = 250;
// 硬看门狗的窗口：进入安全桌面之后超过这么久没有任何进度，就强制恢复桌面并退出。
// 10 秒的依据：助手最长的一段「合法静默」是等解锁那 9 秒（kUnlockWaitMs），而那段等待
// 现在每 2 秒打一行心跳，所以任何超过 10 秒的静默都只能是真卡住。
constexpr DWORD kStallWatchdogMs = 10000;
constexpr std::size_t kInputBatch = 32;
// 等安全桌面重新成为输入桌面的上限与轮询间隔。
// 锁屏瞬间输入桌面会来回切（Default → Winlogon → Default 幕布 → Winlogon），共享助手
// 掀幕布后系统切回 Winlogon 实测在 300ms 量级；4 秒是「慢机器也够」与「不让用户干等」
// 之间的折中。等不到就如实失败，不无限等。
constexpr DWORD kDesktopResyncWaitMs = 4000;
constexpr DWORD kDesktopResyncPollMs = 100;
// SendInput 撞上 win32=5 之后重试前的短退避：给系统把输入桌面切回 Winlogon 的时间。
constexpr DWORD kSendInputRetryDelayMs = 150;
// DESKTOP_ALL_ACCESS = STANDARD_RIGHTS_REQUIRED | 0x01FF。MinGW 的 winuser.h 不导出
// 这个名字；少了 SWITCHDESKTOP 时 SetThreadDesktop 仍成功但 SendInput 会 win32=5
// （inject_win.cpp 有同一处实测记录）。
constexpr DWORD kDesktopAllAccess = 0x000F01FFu;

// 退出码：服务据此映射成解锁结论。与 AckStatus 不同——这里只有「进程视角」的结果。
constexpr int kExitOk = 0;
constexpr int kExitRejected = 2;
constexpr int kExitNotLocked = 3;
constexpr int kExitUnavailable = 4;
constexpr int kExitInternal = 5;
// 锁着，但这一侧面拿不到安全桌面（OpenDesktop(Winlogon) / SwitchDesktop 失败）。
// 与 kExitNotLocked 分开：前者「不需要解锁」，后者「该解锁但我到不了那个桌面」。
constexpr int kExitSecureDesktopUnreachable = 6;

// 进度心跳：任何一行日志都算「还在动」。硬看门狗线程读它判「卡住」。
// 为什么用日志当进度：这一条链路上每一步都会打日志，而**卡住**恰恰是「一行都不打」。
std::atomic<std::uint64_t> g_progress_ms{0};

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

// `SendInput` 的返回值是**唯一**能区分「系统拒收」与「窗口忽略」的证据：
// 收下了但框里没字 = 目标窗口不认这条通道；一个都没收 = UIPI/桌面/BlockInput 挡在系统层。
// 所以每次注入都把 ret / GetLastError / 事件数一起带出来，不再只看 bool。
struct SendResult {
  UINT sent{0};
  UINT count{0};
  DWORD error{0};
};

bool SendInputs(INPUT* inputs, UINT count, SendResult* result = nullptr) {
  const UINT sent = ::SendInput(count, inputs, sizeof(INPUT));
  // GetLastError 必须紧跟 SendInput：中间插任何调用都可能把它改掉。
  const DWORD error = sent == count ? 0 : ::GetLastError();
  if (result != nullptr) {
    result->sent += sent;
    result->count += count;
    if (sent != count) {
      result->error = error;
    }
  }
  const bool ok = sent == count;
  // INPUT 里可能逐字符带着口令码元：发完立刻清零，不等作用域结束（异常路径也要覆盖）。
  Zeroize(inputs, sizeof(INPUT) * count);
  return ok;
}

// 等「安全桌面重新成为输入桌面」并把本线程绑上去（定义在 DesktopNameOf 之后）。
bool EnsureSecureInputDesktop(HDESK* desktop, int session_id, std::string* detail);
std::string DesktopNameOf(HANDLE desktop);

// 有界重试 SendInput：撞上 win32=5（线程桌面不是当前输入桌面）时，等安全桌面重新成为
// 输入桌面并重绑，再重建 INPUT 重发。最多 kSendInputMaxAttempts 次，每次间隔
// kSendInputRetryDelayMs；其它错误不重试（白名单见 ShouldRetrySendInput）。
//
// 为什么用 builder 而不是传 INPUT 数组：SendInputs 发完立刻清零数组（里面可能逐字符
// 带着口令码元），重试必须重建，不能留一份明文副本在栈上。
template <typename BuildInputs>
bool SendInputsWithRetry(HDESK* desktop, int session_id, const char* what, BuildInputs build,
                         SendResult* result, std::string* detail) {
  for (int attempt = 1;; ++attempt) {
    INPUT inputs[kInputBatch]{};
    UINT count = 0;
    build(inputs, &count);
    SendResult local{};
    const bool ok = SendInputs(inputs, count, &local);
    if (ok) {
      if (result != nullptr) {
        result->sent += local.sent;
        result->count += local.count;
      }
      return true;
    }
    if (result != nullptr) {
      result->sent += local.sent;
      result->count += local.count;
      result->error = local.error;
    }
    if (!ShouldRetrySendInput(local.error, attempt)) {
      if (detail != nullptr) {
        *detail = detail::Win32Text(what, local.error);
      }
      return false;
    }
    LogHelper(session_id, std::string("SendInput 重试 what=") + what + " attempt=" +
                              std::to_string(attempt) + " err=" + std::to_string(local.error));
    std::string sync_detail;
    if (!EnsureSecureInputDesktop(desktop, session_id, &sync_detail)) {
      if (detail != nullptr) {
        *detail = std::string(what) + " 后等安全桌面失败：" + sync_detail;
      }
      return false;
    }
    ::Sleep(kSendInputRetryDelayMs);
  }
}

bool TapEnter(HDESK* desktop, int session_id, std::string* detail) {
  return SendInputsWithRetry(
      desktop, session_id, "SendInput(Enter) 未生效",
      [](INPUT* inputs, UINT* count) {
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wVk = VK_RETURN;
        inputs[1] = inputs[0];
        inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
        *count = 2;
      },
      nullptr, detail);
}

// 口令逐字符注入，字符之间留间隔：安全桌面上整串一次 SendInput 会丢字符。
//
// 两条通道，默认走扫描码：
//   * **扫描码**（`KEYEVENTF_SCANCODE`）= 用户手动敲键盘的同一条路。系统按目标窗口的布局
//     把扫描码翻成字符，产生的是普通 WM_KEYDOWN/WM_CHAR。
//   * **UNICODE**（`KEYEVENTF_UNICODE`）= 直接送码点，系统把它当成 `VK_PACKET` 投递。
//     2026-12-21 现场：解锁按钮注入被判 wrong_password，而用户手动敲同一个口令能解锁 ——
//     差别只有注入方式。LogonUI 的密码框是 DirectUI 自绘，这类控件只认按键消息，
//     VK_PACKET 那一份它不处理，于是字符一个都没进框，提交的是空口令。
//     所以 UNICODE 只作兜底：布局里打不出来的字符（中文）只能走它。
constexpr DWORD kTypeCharIntervalMs = 40;

// 在凭据面窗口中央点一下：Activate 只保证窗口被激活，不保证**口令框**拿到键盘焦点。
// 锁屏界面上点一下任意位置都会把焦点交给口令框（用户手动操作时就是这么做的）。
bool ClickScreenPoint(HDESK* desktop, int session_id, LONG x, LONG y, std::string* detail) {
  const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
  const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
  if (screen_w <= 0 || screen_h <= 0) {
    if (detail != nullptr) {
      *detail = "屏幕尺寸非法";
    }
    return false;
  }
  // MOUSEEVENTF_ABSOLUTE 的坐标系是 0..65535 的虚拟桌面归一化坐标。
  const LONG dx = static_cast<LONG>((static_cast<long long>(x) * 65535) / (screen_w - 1));
  const LONG dy = static_cast<LONG>((static_cast<long long>(y) * 65535) / (screen_h - 1));
  return SendInputsWithRetry(
      desktop, session_id, "SendInput(点击屏幕点) 未生效",
      [dx, dy](INPUT* inputs, UINT* count) {
        for (int index = 0; index < 3; ++index) {
          inputs[index].type = INPUT_MOUSE;
          inputs[index].mi.dwFlags =
              MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE;
          inputs[index].mi.dx = dx;
          inputs[index].mi.dy = dy;
        }
        inputs[1].mi.dwFlags |= MOUSEEVENTF_LEFTDOWN;
        inputs[2].mi.dwFlags |= MOUSEEVENTF_LEFTUP;
        *count = 3;
      },
      nullptr, detail);
}

// 焦点判定在下面（要问 GetGUIThreadInfo），这里先声明：点击这一步要用它决定「点不点」。
bool CredentialHasFocus(HWND credential);

bool ClickCredentialCenter(HWND window, HDESK* desktop, int session_id, std::string* detail) {
  if (window == nullptr) {
    if (detail != nullptr) {
      *detail = "凭据面窗口句柄为空";
    }
    return false;
  }
  // 焦点已经在凭据面里就**完全不点**：点一下会把框里已有的内容提交出去，而框里可能是
  // 用户通过远程控制敲进去、还没提交的残留字符（2026-12-22 现场：那一下让 Windows 判
  // 「密码不正确」，用户先看到错误再看到解锁成功）。
  if (CredentialHasFocus(window)) {
    if (detail != nullptr) {
      *detail = "焦点已在凭据面，跳过点击";
    }
    return true;
  }
  RECT rect{};
  if (::GetWindowRect(window, &rect) == FALSE) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("GetWindowRect 失败", ::GetLastError());
    }
    return false;
  }
  // **不点几何中心**：凭据面是全屏窗口，它的中心可能正好落在提交箭头上，点它等于把框里
  // 的内容提交出去。往左偏到 1/4 屏宽 —— 那里要么是口令框的输入区，要么是壁纸，
  // 两种情况都不会触发提交。
  const LONG x = rect.left + (rect.right - rect.left) / 4;
  const LONG y = rect.top + (rect.bottom - rect.top) / 2;
  return ClickScreenPoint(desktop, session_id, x, y, detail);
}

// 共享帧读取器：安全桌面上 DDA 独占、PrintWindow/BitBlt 全黑，所以「这一屏长什么样」
// 只能问共享助手（见 lock_share_reader_win.hpp 的理由）。令牌由服务在投放本进程时带过来。
LockShareFrameReader g_share_reader;

// PrintWindow 的**有界**版本。
//
// 为什么需要：`PrintWindow` 内部是 `SendMessage(WM_PRINT)`，目标窗口的 UI 线程一旦不处理消息
// 它就**永远不返回**。安全桌面上的 LogonUI 在解锁/切换过程中正好会进入这种状态
// （2026-12-22 14:42 现场：助手推进完凭据面之后 5 分钟零输出，进程还在，桌面停在 Winlogon）。
// 系统没有给 PrintWindow 超时参数，所以只能把它放到工作线程上，主线程等一个有界的时间。
//
// 超时之后**不回收那个线程**：它可能永远卡在 SendMessage 里，强行 TerminateThread 会连带
// 弄坏它正抱着的 GDI 对象。进程本身是短命的（助手最多活十几秒），让它随进程一起消失。
bool PrintWindowBounded(HWND window, HDC dc, DWORD flags, DWORD timeout_ms, std::string* detail) {
  struct State {
    HWND window{nullptr};
    HDC dc{nullptr};
    DWORD flags{0};
    BOOL ok{FALSE};
    DWORD error{0};
    HANDLE done{nullptr};
  } state;
  state.window = window;
  state.dc = dc;
  state.flags = flags;
  state.done = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (state.done == nullptr) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("CreateEvent 失败", ::GetLastError());
    }
    return false;
  }
  std::thread([&state]() {
    ::SetLastError(0);
    state.ok = ::PrintWindow(state.window, state.dc, state.flags);
    state.error = ::GetLastError();
    ::SetEvent(state.done);
  }).detach();
  const DWORD waited = ::WaitForSingleObject(state.done, timeout_ms);
  if (waited != WAIT_OBJECT_0) {
    if (detail != nullptr) {
      *detail = "PrintWindow 在 " + std::to_string(timeout_ms) + "ms 内没有返回";
    }
    return false;
  }
  ::CloseHandle(state.done);
  if (state.ok == FALSE) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("PrintWindow 失败", state.error);
    }
    return false;
  }
  return true;
}

// 采一帧安全桌面到内存。返回 false 时 detail 里是「每条路各自为什么不行」。
// 取画面与存盘分开：Type 步骤要在打字前后各采一次、只比口令框那一块（见 BoxRegionChanged）。
bool CaptureSecureDesktopFrame(std::vector<std::uint32_t>* out, std::uint32_t* out_width,
                               std::uint32_t* out_height, std::string* detail) {
  if (out == nullptr || out_width == nullptr || out_height == nullptr) {
    return false;
  }
  const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
  const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
  if (screen_w <= 0 || screen_h <= 0) {
    if (detail != nullptr) {
      *detail = "屏幕尺寸非法";
    }
    return false;
  }
  const auto width = static_cast<std::uint32_t>(screen_w);
  const auto height = static_cast<std::uint32_t>(screen_h);
  std::vector<std::uint32_t>& pixels = *out;
  pixels.assign(static_cast<std::size_t>(width) * height, 0);

  // 路径顺序与采集侧一致：**PrintWindow(LogonUI) → PrintWindow(整屏窗口) → DDA**。
  // 2026-12-21 窗口 7f 的教训：助手侧当时还在直接调 DDA，而 DDA 在安全桌面上被系统
  // 拒绝（DXGI_ERROR_UNSUPPORTED），于是那一帧没采到。同一件事写了两份、只改了一份 ——
  // 现在两条路都走同一套顺序。
  bool captured = false;
  std::string why;
  HWND target = FindLogonUIWindow();
  if (target == nullptr) {
    target = FindFullScreenWindow(screen_w, screen_h);
  }
  if (target != nullptr) {
    HDC screen = ::GetDC(nullptr);
    HDC memory = ::CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = screen_w;
    info.bmiHeader.biHeight = -screen_h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = ::CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (memory != nullptr && dib != nullptr && bits != nullptr) {
      HGDIOBJ previous = ::SelectObject(memory, dib);
      constexpr DWORD kRenderFullContent = 0x2;
      std::string print_detail;
      if (PrintWindowBounded(target, memory, kRenderFullContent, kPrintWindowTimeoutMs,
                             &print_detail)) {
        std::memcpy(pixels.data(), bits, pixels.size() * sizeof(std::uint32_t));
        const double luma = MeasureFrameLuma(pixels.data(), width, height, 4096);
        captured = AcceptCompositedFrame(true, luma, 8.0);
        if (!captured) {
          why = "PrintWindow 出来是黑的";
        }
      } else {
        why = print_detail;
      }
      ::SelectObject(memory, previous);
    }
    if (dib != nullptr) {
      ::DeleteObject(dib);
    }
    if (memory != nullptr) {
      ::DeleteDC(memory);
    }
    if (screen != nullptr) {
      ::ReleaseDC(nullptr, screen);
    }
  } else {
    why = "安全桌面上找不到 LogonUI / 整屏窗口";
  }

  if (!captured) {
    // 最后才退 DDA：它在安全桌面上通常直接 DXGI_ERROR_UNSUPPORTED。
    DesktopDuplicator duplicator;
    std::string init_detail;
    if (duplicator.Init(&init_detail)) {
      std::string acquire_detail;
      for (int attempt = 0; attempt < 20 && !captured; ++attempt) {
        std::uint32_t frame_w = 0;
        std::uint32_t frame_h = 0;
        const DesktopDuplicator::Acquire acquired =
            duplicator.AcquireFrame(pixels.data(), width, width, height, &frame_w, &frame_h,
                                    &acquire_detail);
        if (acquired == DesktopDuplicator::Acquire::kFrame) {
          captured = true;
        } else if (acquired == DesktopDuplicator::Acquire::kNoFrame) {
          ::Sleep(50);
        } else {
          break;
        }
      }
      if (!captured) {
        why += " / DDA：" + acquire_detail;
      }
    } else {
      why += " / DDA 初始化失败：" + init_detail;
    }
  }
  if (!captured) {
    // 最后一条路：共享助手写进共享内存的那一帧。
    // 安全桌面上 DDA 是**独占**的（共享助手占着那一路，我们再开必然 DXGI_ERROR_UNSUPPORTED，
    // 实测 win32=2289696772），PrintWindow/BitBlt 又拿不到合成内容（DWM 不合成安全桌面）。
    // 所以「这一屏长什么样」只能问共享助手 —— 它采得到，`.7` 上能看到锁屏就是它采的。
    std::uint32_t share_w = 0;
    std::uint32_t share_h = 0;
    std::uint64_t share_seq = 0;
    std::string share_detail;
    if (g_share_reader.ready() &&
        g_share_reader.ReadLatest(out, &share_w, &share_h, &share_seq, &share_detail)) {
      *out_width = share_w;
      *out_height = share_h;
      return true;
    }
    why += " / 共享帧：" + (g_share_reader.ready() ? share_detail : std::string("共享段未打开"));
    if (detail != nullptr) {
      *detail = why;
    }
    return false;
  }
  *out_width = width;
  *out_height = height;
  return true;
}

// 口令框区域的像素判据：DirectUI 自绘的框对某条注入通道可能完全不响应，而「没响应」与
// 「响应了但口令错」在日志里长得一样。打字前后各采一帧、只比口令框那一块 —— 变了才算
// 字符真的进去了。阈值取 150 像素：光标闪烁一次约 2×16=32 像素，一个圆点约 30 像素，
// 口令通常 6 个字符以上，所以「只有光标在闪」不会被判成「字符进去了」。
bool BoxRegionChanged(const std::vector<std::uint32_t>& before,
                      const std::vector<std::uint32_t>& after, const RECT& box,
                      std::uint32_t width, std::uint32_t height, int* changed_pixels) {
  if (changed_pixels != nullptr) {
    *changed_pixels = 0;
  }
  if (before.size() != after.size() || width == 0 || height == 0) {
    return false;
  }
  const LONG left = box.left < 0 ? 0 : box.left;
  const LONG top = box.top < 0 ? 0 : box.top;
  const LONG right = box.right > static_cast<LONG>(width) ? static_cast<LONG>(width) : box.right;
  const LONG bottom = box.bottom > static_cast<LONG>(height) ? static_cast<LONG>(height) : box.bottom;
  if (right <= left || bottom <= top) {
    return false;
  }
  int changed = 0;
  for (LONG y = top; y < bottom; ++y) {
    const std::size_t row = static_cast<std::size_t>(y) * width;
    for (LONG x = left; x < right; ++x) {
      if (before[row + static_cast<std::size_t>(x)] != after[row + static_cast<std::size_t>(x)]) {
        ++changed;
      }
    }
  }
  if (changed_pixels != nullptr) {
    *changed_pixels = changed;
  }
  return changed >= 150;
}

// 桌面核对：注入线程挂在哪张桌面、当前输入桌面是哪张、凭据窗口在哪张。
//
// 2026-12-22 的矛盾：`口令框焦点 in_credential=1`、`probe=1`，但
// `口令注入 path=scancode landed=0 changed_px=0` —— 框在、焦点判定说对，字符一个都没进去。
// 而用户手动在远端密码框里打字**能进去**（走共享助手的输入环）。
//
// 领先假设：注入助手与凭据窗口不在同一个桌面。`SendInput` 只落在**本线程所在桌面**的
// 焦点窗口上，桌面不一致就发给了没有窗口的那一张。三个名字必须一致才可能注入成功。
//
// 为什么不用 GetThreadDesktop 查凭据窗口：那个 API 只对**本进程**的线程有效，LogonUI 是
// 别的进程。所以改成「逐个候选桌面 EnumDesktopWindows，看这个 HWND 在不在里面」——
// 这是唯一能跨进程回答「这个窗口在哪张桌面」的办法。
std::string DesktopNameOf(HANDLE desktop) {
  if (desktop == nullptr) {
    return std::string();
  }
  wchar_t buffer[128] = L"";
  DWORD needed = 0;
  if (::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer), &needed) == FALSE) {
    return std::string();
  }
  char utf8[256] = "";
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, buffer, -1, utf8, sizeof(utf8), nullptr,
                                            nullptr);
  return written > 1 ? std::string(utf8) : std::string();
}

// 等「安全桌面重新成为输入桌面」并把本线程绑上去。
//
// 为什么需要：锁屏瞬间输入桌面会来回切（Default → Winlogon → Default 幕布 → Winlogon）。
// 2026-12-23 17:19:12 现场：助手 12.487 绑上瞬态 Winlogon，12.552 系统已切回 Default，
// SendInput(Enter) 返回 win32=5（线程桌面不是输入桌面），助手退出码 4，宿主不重试。
// 这里 100ms 一拍等系统切回 Winlogon（共享助手掀幕布后系统自己切），有界 4 秒；
// 等不到就如实失败，不无限等。
bool EnsureSecureInputDesktop(HDESK* desktop, int session_id, std::string* detail) {
  const ULONGLONG start = ::GetTickCount64();
  const ULONGLONG deadline = start + kDesktopResyncWaitMs;
  bool revealed = false;
  bool waited = false;
  std::string last;
  while (true) {
    bool logonui_running = false;
    bool logonui_known = false;
    (void)IsLogonUIRunning(session_id, &logonui_running, &logonui_known, nullptr);
    if (logonui_known && !logonui_running) {
      if (detail != nullptr) {
        *detail = "会话已解锁（LogonUI 已退出）";
      }
      return false;
    }
    HDESK input = ::OpenInputDesktop(0, FALSE, kDesktopAllAccess);
    if (input != nullptr) {
      const std::string name = DesktopNameOf(input);
      if (IsSecureDesktopName(name)) {
        const std::string thread_desktop =
            DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
        if (::SetThreadDesktop(input)) {
          if (desktop != nullptr && *desktop != nullptr && *desktop != input) {
            ::CloseDesktop(*desktop);
          }
          if (desktop != nullptr) {
            *desktop = input;
          }
          if (waited || thread_desktop != name) {
            LogHelper(session_id, "输入桌面重绑 desktop=" + name + " waited_ms=" +
                                      std::to_string(::GetTickCount64() - start));
          }
          return true;
        }
        if (thread_desktop == name) {
          // 已经在这张桌面上（个别状态下 SetThreadDesktop 会拒绝同桌面重绑）：不用换。
          ::CloseDesktop(input);
          if (waited) {
            LogHelper(session_id, "输入桌面就绪 desktop=" + name + " waited_ms=" +
                                      std::to_string(::GetTickCount64() - start));
          }
          return true;
        }
        last = detail::Win32Text("SetThreadDesktop(Winlogon) 失败", ::GetLastError());
        ::CloseDesktop(input);
      } else {
        last = "input_desktop=" + (name.empty() ? std::string("?") : name);
        // 幕布态（input=Default）：共享助手会掀幕布让系统切回 Winlogon。本线程若已在
        // Default 上（启动路径），自己掀一次；在 Winlogon 上时 SendInput 同样会 win32=5，
        // 只能等系统切回来。
        if (!revealed && logonui_running) {
          const std::string thread_desktop =
              DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
          if (!IsSecureDesktopName(thread_desktop)) {
            revealed = true;
            std::string reveal_detail;
            const bool ok = RevealLockScreen(&reveal_detail);
            LogHelper(session_id, "输入桌面重绑 掀幕布 ok=" + std::string(ok ? "1" : "0") + " " +
                                      reveal_detail);
          }
        }
        ::CloseDesktop(input);
      }
    } else {
      last = detail::Win32Text("OpenInputDesktop 失败", ::GetLastError());
    }
    if (::GetTickCount64() >= deadline) {
      if (detail != nullptr) {
        *detail = "等安全桌面重新成为输入桌面超时 waited_ms=" +
                  std::to_string(::GetTickCount64() - start) + " " + last;
      }
      return false;
    }
    waited = true;
    ::Sleep(kDesktopResyncPollMs);
  }
}

struct DesktopProbe {
  bool found = false;
  std::string name;
};

// 在候选桌面里找 target 这个窗口。候选是 Default / Winlogon 与本线程当前桌面。
std::string DesktopOfWindow(HWND target) {
  if (target == nullptr) {
    return std::string();
  }
  const char* candidates[] = {"Default", "Winlogon"};
  for (const char* candidate : candidates) {
    wchar_t wide[64] = L"";
    ::MultiByteToWideChar(CP_UTF8, 0, candidate, -1, wide, 64);
    const HDESK desktop = ::OpenDesktopW(wide, 0, FALSE, DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
    if (desktop == nullptr) {
      continue;
    }
    struct Context {
      HWND target;
      bool found;
    } context{target, false};
    ::EnumDesktopWindows(
        desktop,
        [](HWND window, LPARAM param) -> BOOL {
          auto* ctx = reinterpret_cast<Context*>(param);
          if (ctx != nullptr && window == ctx->target) {
            ctx->found = true;
            return FALSE;
          }
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    ::CloseDesktop(desktop);
    if (context.found) {
      return std::string(candidate);
    }
  }
  return std::string();
}

// 焦点是不是在凭据面里：SendInput 落在**焦点窗口**上，焦点不在口令框时字符会掉进登录界面
// 的别处（或干脆没人收），而日志里看起来一切正常。
bool CredentialHasFocus(HWND credential) {
  if (credential == nullptr) {
    return false;
  }
  const DWORD thread = ::GetWindowThreadProcessId(credential, nullptr);
  if (thread == 0) {
    return false;
  }
  GUITHREADINFO info{};
  info.cbSize = sizeof(info);
  if (::GetGUIThreadInfo(thread, &info) == FALSE || info.hwndFocus == nullptr) {
    return false;
  }
  return info.hwndFocus == credential || ::IsChild(credential, info.hwndFocus) != FALSE ||
         ::GetParent(info.hwndFocus) == credential;
}

// 注入落在凭据面窗口上，键位必须按**那个窗口所属线程**的布局算：本线程的布局是进程创建时
// 继承来的，用户切过输入法之后它就不再等于登录界面的布局。
HKL CredentialLayout(HWND credential) {
  if (credential != nullptr) {
    const DWORD thread = ::GetWindowThreadProcessId(credential, nullptr);
    if (thread != 0) {
      const HKL layout = ::GetKeyboardLayout(thread);
      if (layout != nullptr) {
        return layout;
      }
    }
  }
  return ::GetKeyboardLayout(0);
}

// 口令框的像素探针：打字前后各采一帧，只比口令框那一块。
// 判据的意义见 BoxRegionChanged —— 它把「字符没进框」与「进了框但口令错」分开。
struct BoxProbe {
  std::vector<std::uint32_t> baseline;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  RECT box{};
  bool ready = false;
  double baseline_spread = 0.0;

  void Capture(HWND credential) {
    ready = credential != nullptr && ::GetWindowRect(credential, &box) != FALSE &&
            CaptureSecureDesktopFrame(&baseline, &width, &height, nullptr);
    if (!ready) {
      return;
    }
    // **纯黑帧不能当基线**：两张黑图比出来 `changed_px=0`，于是「字符没进框」与
    // 「我根本没采到画面」在日志里长得一模一样。2026-12-22 15:59 的
    // `landed=0 changed_px=0 probe=1` 就是这一类（那一帧 spread 只有 2.09）。
    // 判成不可用之后 `landed` 会如实报 `?`，而不是一个假的 0。
    const double spread = MeasureFrameSpread(baseline.data(), width, height, 4096);
    if (!FrameUsableAsBaseline(baseline.data(), width, height, kBaselineMinSpread)) {
      ready = false;
      baseline_spread = spread;
      return;
    }
    baseline_spread = spread;
  }

  // 返回 true = 口令框区域变了（字符进去了）；changed 里是变化的像素数。
  bool Changed(int* changed) const {
    std::vector<std::uint32_t> after;
    std::uint32_t after_w = 0;
    std::uint32_t after_h = 0;
    if (!ready || !CaptureSecureDesktopFrame(&after, &after_w, &after_h, nullptr)) {
      return false;
    }
    return BoxRegionChanged(baseline, after, box, width, height, changed);
  }
};

// 打字之前把凭据面推到「口令框」这一屏。
//
// 2026-12-22 现场：`unlock_pre` 截图显示屏幕停在**上一次失败留下的错误态**
// （头像 + 「密码不正确。请再试一次。」+「确定」），画面上没有口令框。`SendInput`
// 的 12 个事件被系统全部收下（`ret=12 err=0`），却落在一个只有按钮的界面上 ——
// 于是 `landed=0`，Submit 提交空口令，错误态再生一次，下一次还是打空。
//
// 所以：错误态必须先点掉「确定」。点完重新判一次，两次结论都进日志。
CredentialStage EnsurePasswordStage(int session_id, HDESK* desktop) {
  std::vector<std::uint32_t> frame;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::string capture_detail;
  // **先等安全桌面真的画出内容**。
  //
  // 2026-12-22 15:59 现场：`switched=1`（从 Default 切到 Winlogon）之后 2 秒就打字，
  // 而那一帧 `unlock_pre` 的 spread 只有 2.09（纯黑）—— 口令框根本没画出来，
  // 12 个事件被系统收下却落在空处。同一台机器 15:17 `switched=0`（本来就在 Winlogon）
  // 时 spread=27.33，打字就进去了。
  //
  // 所以这里轮询到「这一帧有内容」为止（上限 kSecureDesktopRenderWaitMs）。等不到也继续 ——
  // 盲打至少还有机会，但日志里必须留下「等了几拍、最后一帧多黑」。
  const ULONGLONG render_deadline = ::GetTickCount64() + kSecureDesktopRenderWaitMs;
  std::uint32_t render_attempts = 0;
  double last_spread = 0.0;
  while (true) {
    ++render_attempts;
    frame.clear();
    if (!CaptureSecureDesktopFrame(&frame, &width, &height, &capture_detail)) {
      if (::GetTickCount64() >= render_deadline) {
        LogHelper(session_id, "凭据面状态 stage=? 采帧失败 " + capture_detail);
        return CredentialStage::Unknown;
      }
      ::Sleep(kSecureDesktopRenderPollMs);
      continue;
    }
    last_spread = MeasureFrameSpread(frame.data(), width, height, 4096);
    if (FrameUsableAsBaseline(frame.data(), width, height, kBaselineMinSpread)) {
      break;
    }
    if (::GetTickCount64() >= render_deadline) {
      LogHelper(session_id, "安全桌面未出画面 attempts=" + std::to_string(render_attempts) +
                                " spread=" + std::to_string(last_spread) + "（继续盲打）");
      break;
    }
    ::Sleep(kSecureDesktopRenderPollMs);
  }
  StageVerdict verdict = ClassifyCredentialStage(
      reinterpret_cast<const std::uint8_t*>(frame.data()), static_cast<long>(width),
      static_cast<long>(height));
  LogHelper(session_id, std::string("凭据面状态 stage=") + CredentialStageName(verdict.stage));
  if (verdict.stage != CredentialStage::Error) {
    return verdict.stage;
  }
  std::string click_detail;
  const bool dismissed =
      ClickScreenPoint(desktop, session_id, verdict.button_left + verdict.button_width / 2,
                       verdict.button_top + verdict.button_height / 2, &click_detail);
  LogHelper(session_id, "凭据面错误态 点确定=" + std::string(dismissed ? "1" : "0") +
                            (dismissed ? std::string() : " " + click_detail));
  ::Sleep(kWakeSettleMs);
  frame.clear();
  if (!CaptureSecureDesktopFrame(&frame, &width, &height, &capture_detail)) {
    LogHelper(session_id, "凭据面状态 after_dismiss=? 采帧失败 " + capture_detail);
    return CredentialStage::Unknown;
  }
  verdict = ClassifyCredentialStage(reinterpret_cast<const std::uint8_t*>(frame.data()),
                                    static_cast<long>(width), static_cast<long>(height));
  LogHelper(session_id, std::string("凭据面状态 after_dismiss=") +
                            CredentialStageName(verdict.stage));
  return verdict.stage;
}

// 打字之前先把口令框清空。
//
// 为什么：上一次尝试留下的字符如果还在框里，这次再打就是「旧字符 + 新口令」→ 必然
// wrong_password。用户手动打字能成功，很可能正是因为他手动清过。
// 用 24 次 Backspace 而不是 Ctrl+A + Delete：Backspace 在任何输入控件上都有效，
// 不依赖「全选」语义。
bool ClearCredentialBox(HDESK* desktop, int session_id, std::string* detail) {
  for (int index = 0; index < 24; ++index) {
    if (!SendInputsWithRetry(
            desktop, session_id, "SendInput(清空口令框) 未生效",
            [](INPUT* pair, UINT* count) {
              pair[0].type = INPUT_KEYBOARD;
              pair[0].ki.wVk = VK_BACK;
              pair[1] = pair[0];
              pair[1].ki.dwFlags = KEYEVENTF_KEYUP;
              *count = 2;
            },
            nullptr, detail)) {
      return false;
    }
    ::Sleep(10);
  }
  return true;
}

// 扫描码注入：与用户手动敲键盘逐字节等价（见 kTypeCharIntervalMs 上方的现场对照）。
bool SendScancodeStrokes(HDESK* desktop, int session_id, const std::vector<KeyStroke>& strokes,
                         std::string* detail, SendResult* total) {
  for (const KeyStroke& stroke : strokes) {
    if (!SendInputsWithRetry(
            desktop, session_id, "SendInput(口令扫描码) 未生效",
            [&stroke](INPUT* inputs, UINT* count) {
              UINT n = 0;
              if (stroke.shift) {
                inputs[n].type = INPUT_KEYBOARD;
                inputs[n].ki.wVk = VK_LSHIFT;
                ++n;
              }
              // 键本身：wVk 留空 + KEYEVENTF_SCANCODE，系统按布局翻成字符（与物理键盘同一条路）。
              inputs[n].type = INPUT_KEYBOARD;
              inputs[n].ki.wScan = stroke.scan;
              inputs[n].ki.dwFlags = KEYEVENTF_SCANCODE;
              ++n;
              inputs[n] = inputs[n - 1];
              inputs[n].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
              ++n;
              if (stroke.shift) {
                inputs[n].type = INPUT_KEYBOARD;
                inputs[n].ki.wVk = VK_LSHIFT;
                inputs[n].ki.dwFlags = KEYEVENTF_KEYUP;
                ++n;
              }
              *count = n;
            },
            total, detail)) {
      return false;
    }
    ::Sleep(kTypeCharIntervalMs);
  }
  return true;
}

// 兜底通道：直接送码点，绕开布局。只用于「布局里打不出来」与「扫描码打进去框里没反应」。
bool TypePasswordUnicode(HDESK* desktop, int session_id, std::wstring_view wide,
                         std::string* detail, SendResult* total) {
  const auto units = static_cast<int>(wide.size());
  for (int index = 0; index < units; ++index) {
    const wchar_t unit = wide[static_cast<std::size_t>(index)];
    if (!SendInputsWithRetry(
            desktop, session_id, "SendInput(口令) 未生效",
            [unit](INPUT* pair, UINT* count) {
              pair[0].type = INPUT_KEYBOARD;
              pair[0].ki.wVk = 0;
              pair[0].ki.wScan = static_cast<WORD>(unit);
              pair[0].ki.dwFlags = KEYEVENTF_UNICODE;
              pair[1] = pair[0];
              pair[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
              *count = 2;
            },
            total, detail)) {
      return false;
    }
    ::Sleep(kTypeCharIntervalMs);
  }
  return true;
}

// 规划出来的击键序列的指纹：`len` + 前 8 个扫描码的十六进制 + 同 8 个的 Shift 位。
// 这是「字符 → 按键」这一步的唯一证据 —— 字符串三跳一致、扫描码却错，就是这里错。
std::string ScancodeFingerprint(const std::vector<KeyStroke>& strokes) {
  const std::size_t shown = strokes.size() < 8 ? strokes.size() : 8;
  std::string out = "len=" + std::to_string(strokes.size()) + " codes=";
  char hex[3];
  for (std::size_t index = 0; index < shown; ++index) {
    std::snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(strokes[index].scan));
    out += hex;
  }
  out += " shift=";
  for (std::size_t index = 0; index < shown; ++index) {
    out += strokes[index].shift ? '1' : '0';
  }
  return out;
}

// 口令注入的唯一入口：转换 → 选通道 → 清零。
// 清零放在这里而不是各通道里，是为了「任何一条通道返回失败时缓冲也一定被清」。
// `force_unicode` 只给「扫描码打进去框里没反应」的兜底用（见 Type 步骤的像素判据）。
// `scancode_hop` 回填规划出来的击键指纹（走 UNICODE 通道时留空）；
// `result` 回填 SendInput 的 ret / err / 事件数。
bool TypePassword(const std::string& utf8, HKL layout, bool force_unicode, HDESK* desktop,
                  int session_id, std::string* detail, std::string* scancode_hop,
                  SendResult* result) {
  std::vector<wchar_t> wide;
  if (!detail::Utf8ToWide(utf8, &wide)) {
    *detail = "口令不是合法 UTF-8";
    return false;
  }
  std::vector<KeyStroke> strokes;
  const std::wstring_view units(wide.data(), wide.size());
  const bool typable = !force_unicode && PlanScancodeStrokes(units, layout, &strokes);
  if (typable && scancode_hop != nullptr) {
    *scancode_hop = ScancodeFingerprint(strokes);
  }
  const bool ok = typable ? SendScancodeStrokes(desktop, session_id, strokes, detail, result)
                          : TypePasswordUnicode(desktop, session_id, units, detail, result);
  Zeroize(wide.data(), wide.size() * sizeof(wchar_t));
  return ok;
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
  // 口令在每一跳的「长度 + 指纹」：现场「手动打字能解锁、解锁按钮报密码错误」说明
  // 注入这条路上某一跳把字符串弄坏了。五跳的 len 与 sha8 必须完全一致。
  {
    // 明文只交给 SecretFingerprint，日志语句里只剩长度与指纹（见那个头文件的理由）。
    const std::string hop = session::SecretFingerprint(password);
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
              DesktopNameOf(::GetThreadDesktop(::GetCurrentThreadId()));
          const HDESK input_desktop_handle = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
          const std::string input_desktop = DesktopNameOf(input_desktop_handle);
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
        std::string scancode_hop;
        SendResult send{};
        if (!TypePassword(password, layout, /*force_unicode=*/false, &desktop, session_id,
                          &detail, &scancode_hop, &send)) {
          LogHelper(session_id, detail);
          ::CloseDesktop(desktop);
          return kExitUnavailable;
        }
        if (!scancode_hop.empty()) {
          LogHelper(session_id, "pwd_hop=scancode " + scancode_hop);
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
                            &detail, nullptr, &retry_send)) {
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
