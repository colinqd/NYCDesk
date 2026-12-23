// 会话内助手的输入注入与凭据面动作：SendInput 有界重试、安全桌面取帧、凭据面推进与口令注入。
//
// 从 helper_win.cpp 拆出（NYCD-372）：这一整块只做「把口令送进安全桌面上的口令框」，
// 主流程（锁态判定、桌面守卫、解锁等待与进程投放）留在 helper_win.cpp。

#include "helper_internal.hpp"

#include <windows.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nycdesk/unlock/bounded_call.hpp"
#include "nycdesk/unlock/desktop_dup.hpp"
#include "nycdesk/unlock/inject_guard.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/secure_window_win.hpp"
#include "win_detail.hpp"

namespace nycdesk {
namespace unlock {
namespace helper_detail {

// `SendInput` 的返回值是**唯一**能区分「系统拒收」与「窗口忽略」的证据：
// 收下了但框里没字 = 目标窗口不认这条通道；一个都没收 = UIPI/桌面/BlockInput 挡在系统层。
// 所以每次注入都把 ret / GetLastError / 事件数一起带出来，不再只看 bool。
bool SendInputs(INPUT* inputs, UINT count, SendResult* result) {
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



// PrintWindow 的**有界**版本。
//
// 为什么需要：`PrintWindow` 内部是 `SendMessage(WM_PRINT)`，目标窗口的 UI 线程一旦不处理消息
// 它就**永远不返回**。安全桌面上的 LogonUI 在解锁/切换过程中正好会进入这种状态
// （2026-12-22 14:42 现场：助手推进完凭据面之后 5 分钟零输出，进程还在，桌面停在 Winlogon）。
// 系统没有给 PrintWindow 超时参数，所以只能把它放到工作线程上，主线程等一个有界的时间。
//
// 超时之后**不回收那个线程**：它可能永远卡在 SendMessage 里，强行 TerminateThread 会连带
// 弄坏它正抱着的 GDI 对象。状态由 shared_ptr 续命（见 bounded_call.hpp），调用方在
// kTimeout 时**不得释放**传进来的 DC/DIB —— 工作线程可能仍在用它们；进程本身是短命的
// （助手最多活十几秒），让这些对象随进程一起消失。
PrintWindowOutcome PrintWindowBounded(HWND window, HDC dc, DWORD flags, DWORD timeout_ms,
                                      std::string* detail) {
  const BoundedCallResult result = RunBoundedDetached(
      [window, dc, flags]() {
        ::SetLastError(0);
        const BOOL ok = ::PrintWindow(window, dc, flags);
        return std::make_pair(ok != FALSE, static_cast<std::uint32_t>(::GetLastError()));
      },
      timeout_ms);
  if (result.outcome == BoundedCallOutcome::kTimeout) {
    if (detail != nullptr) {
      *detail = "PrintWindow 在 " + std::to_string(timeout_ms) + "ms 内没有返回";
    }
    return PrintWindowOutcome::kTimeout;
  }
  if (result.outcome == BoundedCallOutcome::kFailed) {
    if (detail != nullptr) {
      *detail = detail::Win32Text("PrintWindow 失败", static_cast<DWORD>(result.error));
    }
    return PrintWindowOutcome::kFailed;
  }
  return PrintWindowOutcome::kOk;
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
    // screen 只用来建兼容 DC，建完就能还；memory 是独立对象，不依赖它。
    if (screen != nullptr) {
      ::ReleaseDC(nullptr, screen);
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = screen_w;
    info.bmiHeader.biHeight = -screen_h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = ::CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool keep_gdi_alive = false;
    if (memory != nullptr && dib != nullptr && bits != nullptr) {
      HGDIOBJ previous = ::SelectObject(memory, dib);
      constexpr DWORD kRenderFullContent = 0x2;
      std::string print_detail;
      const PrintWindowOutcome outcome = PrintWindowBounded(
          target, memory, kRenderFullContent, kPrintWindowTimeoutMs, &print_detail);
      if (outcome == PrintWindowOutcome::kOk) {
        std::memcpy(pixels.data(), bits, pixels.size() * sizeof(std::uint32_t));
        const double luma = MeasureFrameLuma(pixels.data(), width, height, 4096);
        captured = AcceptCompositedFrame(true, luma, 8.0);
        if (!captured) {
          why = "PrintWindow 出来是黑的";
        }
      } else {
        why = print_detail;
      }
      if (outcome == PrintWindowOutcome::kTimeout) {
        // 超时：工作线程可能仍卡在 PrintWindow 里用着 memory/dib，绝不释放它们
        // （连同 SelectObject 的还原一起跳过），随短命助手进程一起消失。
        keep_gdi_alive = true;
      } else {
        ::SelectObject(memory, previous);
      }
    }
    if (!keep_gdi_alive) {
      if (dib != nullptr) {
        ::DeleteObject(dib);
      }
      if (memory != nullptr) {
        ::DeleteDC(memory);
      }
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

// 口令框区域的像素判据：实现见 nycdesk/unlock/box_region.hpp（纯逻辑，MinGW 单测直接钉住）。
// 这里只做 RECT → PixelBox 的搬运，不再保留第二份判据。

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

// 口令注入的唯一入口：转换 → 选通道 → 清零。
// 清零放在这里而不是各通道里，是为了「任何一条通道返回失败时缓冲也一定被清」。
// `force_unicode` 只给「扫描码打进去框里没反应」的兜底用（见 Type 步骤的像素判据）。
// `result` 回填 SendInput 的 ret / err / 事件数。
// 扫描码序列**不返回给日志**：前 8 个扫描码 + Shift 位就是逐字符可还原的口令前缀
// （NYCD-352 F-01），排障需要的长度已经在上面 `pwd_hop=helper` 那一行里。
bool TypePassword(const std::string& utf8, HKL layout, bool force_unicode, HDESK* desktop,
                  int session_id, std::string* detail, SendResult* result) {
  std::vector<wchar_t> wide;
  if (!detail::Utf8ToWide(utf8, &wide)) {
    *detail = "口令不是合法 UTF-8";
    return false;
  }
  std::vector<KeyStroke> strokes;
  const std::wstring_view units(wide.data(), wide.size());
  const bool typable = !force_unicode && PlanScancodeStrokes(units, layout, &strokes);
  const bool ok = typable ? SendScancodeStrokes(desktop, session_id, strokes, detail, result)
                          : TypePasswordUnicode(desktop, session_id, units, detail, result);
  Zeroize(wide.data(), wide.size() * sizeof(wchar_t));
  return ok;
}

}  // namespace helper_detail
}  // namespace unlock
}  // namespace nycdesk
