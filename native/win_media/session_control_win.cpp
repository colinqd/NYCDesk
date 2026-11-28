// 会话控制的 Windows 实现：LockWorkStation() + 全屏置顶隐私遮罩。
//
// 边界（平台层只做 OS 调用）：这里不认识协议、不认识会话、不判断「该不该锁」。
// 状态机在 native/common/src/session/session_control.cpp，本文件只回答两件事：
//   * 这个调用成不成功（含 GetLastError 原文）；
//   * 遮罩是不是**已经从这个进程的捕获里排除掉了**（WDA_EXCLUDEFROMCAPTURE）。
//
// 为什么遮罩要单独一条线程跑消息循环：窗口一旦不在创建它的线程上泵消息，DWM 会把它
// 标成「无响应」，置顶关系与重绘都可能失效——表现是遮罩在切换全屏应用后消失一格，
// 或者盖不住后来置顶的窗口。专用线程 + 自己的 GetMessage 循环最省心，也不占用会话线程
// （那条线程每帧都在采集/编码）。

#include "session_control_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <thread>

namespace nycdesk {
namespace platform {
namespace {

constexpr wchar_t kOverlayClass[] = L"NYCDeskPrivacyOverlayWindow";
constexpr wchar_t kOverlayTitle[] = L"NYCDesk 隐私屏";
// 提示语写两行、字小、颜色暗：遮罩的用途是「不让旁人看见」，不是「摆一块提示牌」。
// 这行字只是为了让机主回来时知道屏幕没坏。
constexpr wchar_t kOverlayHint[] = L"远程会话进行中\nRemote session in progress";
constexpr COLORREF kOverlayText = RGB(96, 96, 96);

// 遮罩窗口的跨线程状态。跨线程只通过 SendMessage/HWND 触碰（同步，等价于一把锁），
// 原子量只用于「另一条线程读一眼」的布尔/句柄。
struct OverlayWindow {
  std::atomic<HWND> hwnd{nullptr};
  std::atomic<DWORD> last_error{0};
  std::atomic<bool> capture_excluded{false};
  HANDLE ready{nullptr};  // 线程建窗口完成后置位（自动复位事件）
  std::thread thread;
};

// 刻意**不回收**：这个对象里有一个 std::thread，如果它作为全局对象在进程收尾时被析构，
// 而线程还在跑，std::thread 的析构会直接 std::terminate（MSVC 下表现为 0xC0000409
// 快速失败，看起来像内存越界，其实是「terminate 一个可 join 的 thread」）。
// 走进程级泄漏：窗口与线程跟进程一起被 OS 收掉，退出路径上不多一个会崩的点。
OverlayWindow& g_overlay = *new OverlayWindow();

void PaintOverlay(HWND hwnd) {
  PAINTSTRUCT paint{};
  HDC dc = BeginPaint(hwnd, &paint);
  if (dc == nullptr) {
    return;
  }
  RECT client{};
  GetClientRect(hwnd, &client);
  FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));

  HGDIOBJ previous = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, kOverlayText);
  RECT text = client;
  DrawTextW(dc, kOverlayHint, -1, &text, DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  SelectObject(dc, previous);
  EndPaint(hwnd, &paint);
}

// 应用「从捕获中排除」这一条。返回 true = 本窗口已声明排除（远端仍能看到真实画面）。
bool ApplyCaptureExclusion(HWND hwnd, DWORD* os_error) {
  // WDA_EXCLUDEFROMCAPTURE 需要 Win10 2004+。失败时**不降级成 WDA_MONITOR**：
  // 那样做本机与远端都变成一片黑，看起来像成功，实际等于把功能变成了 0。
  if (SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
    return true;
  }
  if (os_error != nullptr) {
    *os_error = GetLastError();
  }
  return false;
}

// 覆盖整块虚拟桌面（所有显示器）。每次显示都重新量：会话途中插一块屏是常见事。
void CoverVirtualDesktop(HWND hwnd) {
  const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void ShowOverlayNow(HWND hwnd) {
  CoverVirtualDesktop(hwnd);
  DWORD error = 0;
  const bool excluded = ApplyCaptureExclusion(hwnd, &error);
  g_overlay.capture_excluded.store(excluded);
  g_overlay.last_error.store(excluded ? 0 : error);
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  // 置顶要在 ShowWindow 之后再要一次：SHOWNOACTIVATE 不会改 Z 序。
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  UpdateWindow(hwnd);
}

void HideOverlayNow(HWND hwnd) {
  ShowWindow(hwnd, SW_HIDE);
  g_overlay.capture_excluded.store(false);
  g_overlay.last_error.store(0);
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_PAINT:
      PaintOverlay(hwnd);
      return 0;
    case WM_ERASEBKGND:
      return 1;  // WM_PAINT 里整块填黑，擦背景只是多一次闪
    case WM_DISPLAYCHANGE:
      // 显示器变化后窗口尺寸必须跟着变，否则遮罩只盖住旧的那一块。
      if (IsWindowVisible(hwnd) != FALSE) {
        CoverVirtualDesktop(hwnd);
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

void RunOverlayThread() {
  // 线程级 DPI 感知：不设的话，125%/150% 缩放的机器上 GetSystemMetrics 给的是逻辑像素，
  // 窗口只能盖住屏幕的一部分（右下角会漏出真实画面）。
  (void)SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HINSTANCE instance = GetModuleHandleW(nullptr);
  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = OverlayProc;
  window_class.hInstance = instance;
  window_class.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  window_class.lpszClassName = kOverlayClass;
  // 已注册过（第二次进会话）时返回 0 + ERROR_CLASS_ALREADY_EXISTS，可以忽略。
  RegisterClassExW(&window_class);

  // WS_EX_TRANSPARENT 是**功能前提**不是美化：遮罩必须对点击透明，注入的鼠标事件
  // 才会落到下面的真实窗口上。少了它，隐私屏一开就等于把自己的远程控制关掉了——
  // 本地屏幕上什么都看不见，点击却全打在遮罩上。
  // WS_EX_NOACTIVATE：不抢前台，键盘注入照旧进当前应用。
  // WS_EX_TOOLWINDOW：不出现在 Alt+Tab / 任务栏里（它不是应用窗口）。
  const HWND hwnd = CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kOverlayClass,
      kOverlayTitle, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
  if (hwnd == nullptr) {
    g_overlay.last_error.store(GetLastError());
    SetEvent(g_overlay.ready);
    return;
  }
  g_overlay.hwnd.store(hwnd);
  SetEvent(g_overlay.ready);

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  g_overlay.hwnd.store(nullptr);
}

// 启动遮罩线程并等它建好窗口（或失败）。返回 false 时 last_error 有原因。
bool EnsureOverlayWindow() {
  if (g_overlay.hwnd.load() != nullptr) {
    return true;
  }
  if (g_overlay.thread.joinable()) {
    // 线程还在但窗口没了：不重开第二条线程（那会留下两条消息循环抢同一个类）。
    return false;
  }
  if (g_overlay.ready == nullptr) {
    g_overlay.ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_overlay.ready == nullptr) {
      g_overlay.last_error.store(GetLastError());
      return false;
    }
  }
  g_overlay.thread = std::thread(RunOverlayThread);
  // 5s 上限：建窗口是本地调用，正常在毫秒级返回。等不到就按失败处理，免得一个坏掉的
  // 桌面把会话线程挂死——那看起来会像「点了隐私屏，整个远程卡住」。
  const DWORD waited = WaitForSingleObject(g_overlay.ready, 5000);
  if (waited != WAIT_OBJECT_0 || g_overlay.hwnd.load() == nullptr) {
    if (g_overlay.last_error.load() == 0) {
      g_overlay.last_error.store(static_cast<DWORD>(waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_NOT_READY));
    }
    return false;
  }
  return true;
}

class WinSessionControl final : public session::SessionControlBackend {
 public:
  Status LockScreen(std::uint32_t* os_error) override {
    // 成功的返回码本身没有信息量：真正的证据是「桌面被切到 Winlogon 安全桌面」，
    // 那由宿主日志、事件日志（4624/4634）与用户的眼睛给出，不是这个 BOOL。
    if (LockWorkStation()) {
      return Status::Ok;
    }
    if (os_error != nullptr) {
      *os_error = GetLastError();
    }
    return Status::Internal;
  }

  Status SetPrivacyScreen(bool enabled, session::PrivacyScreenResult* result) override {
    session::PrivacyScreenResult local{};
    session::PrivacyScreenResult* out = result != nullptr ? result : &local;
    *out = session::PrivacyScreenResult{};
    if (!EnsureOverlayWindow()) {
      out->outcome = session::PrivacyScreenOutcome::Failed;
      out->os_error = g_overlay.last_error.load();
      return Status::Internal;
    }
    const HWND hwnd = g_overlay.hwnd.load();
    if (enabled) {
      // 同值重复开启是幂等的：重量一次位置再显示，不叠加第二个窗口。
      ShowOverlayNow(hwnd);
      if (g_overlay.capture_excluded.load()) {
        out->outcome = session::PrivacyScreenOutcome::Applied;
        return Status::Ok;
      }
      // 遮罩确实上屏了，但排除失败：本机黑、远端也黑。这是**降级**，必须如实上报。
      out->outcome = session::PrivacyScreenOutcome::Degraded;
      out->os_error = g_overlay.last_error.load();
      return Status::Ok;
    }
    HideOverlayNow(hwnd);
    out->outcome = session::PrivacyScreenOutcome::Applied;
    return Status::Ok;
  }
};

}  // namespace

session::SessionControlBackend* WindowSessionControl() {
  // 进程级单例，刻意不回收（理由见头文件）：窗口线程跟着进程一起退出最省事。
  static WinSessionControl* instance = new WinSessionControl();
  return instance;
}

}  // namespace platform
}  // namespace nycdesk
