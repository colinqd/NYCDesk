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

#include "input_block_win.hpp"
#include "win_text.hpp"

#include "nycdesk/common/attempt_thread.hpp"
#include "nycdesk/session/privacy_screen_content.hpp"
#include "nycdesk/unlock/auto_unlock.hpp"
#include "nycdesk/unlock/auto_unlock_win.hpp"
#include "nycdesk/unlock/keyfile.hpp"
#include "nycdesk/unlock/lock_screen.hpp"
#include "nycdesk/unlock/platform.hpp"
#include "nycdesk/unlock/service_state.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <wtsapi32.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nycdesk {
namespace platform {
namespace {

// 解锁互斥：手动与自动两条路径共用这一把（宿主进程内）。它们最终走同一条助手管道，
// 交错起来就是同一个口令被拆成两截打进登录框。
//
// 锁屏画面里用户的按键**不在这一把之下**：那走共享段输入环 → 锁屏助手自己的 SendInput
// （unlock_service/src/lock_helper_win.cpp），是另一个进程。它与解锁助手共用的是**服务侧**
// 那把跨进程互斥 Global\NYCDeskInjectorSlot（unlock_service/src/inject_slot_win.cpp），
// 抢不到就整批丢弃、不排队 —— 所以「自动注入旧口令 + 用户同时打字」不会交错。
std::mutex g_unlock_gate;

constexpr wchar_t kOverlayClass[] = L"NYCDeskPrivacyOverlayWindow";
constexpr wchar_t kOverlayTitle[] = L"NYCDesk 隐私屏";
// 自定义文本的颜色：遮罩的用途是「不让旁人看见」，文字只在用户主动配置时出现，
// 默认画面不画任何文字（用户口径：隐私屏屏幕上不需要任何提示）。
constexpr COLORREF kOverlayText = RGB(96, 96, 96);
// 遮罩线程上的自定义消息：低级钩子必须装在带消息循环的线程上（见 input_block_win.hpp）。
constexpr UINT kMsgInstallInputBlock = WM_APP + 0x101;
constexpr UINT kMsgUninstallInputBlock = WM_APP + 0x102;

// 遮罩窗口的跨线程状态。跨线程只通过 SendMessage/HWND 触碰（同步，等价于一把锁），
// 原子量只用于「另一条线程读一眼」的布尔/句柄。
struct OverlayWindow {
  std::atomic<HWND> hwnd{nullptr};
  std::atomic<DWORD> last_error{0};
  std::atomic<bool> capture_excluded{false};
  std::atomic<bool> input_blocked{false};
  std::atomic<DWORD> input_block_error{0};
  std::atomic<bool> image_failure_logged{false};
  std::mutex content_mutex;
  std::wstring content_text;
  std::wstring content_image;
  std::shared_ptr<AttemptThread> attempt;
};

// 刻意**不回收**：这个对象里有一个 std::thread，如果它作为全局对象在进程收尾时被析构，
// 而线程还在跑，std::thread 的析构会直接 std::terminate（MSVC 下表现为 0xC0000409
// 快速失败，看起来像内存越界，其实是「terminate 一个可 join 的 thread」）。
// 走进程级泄漏：窗口与线程跟进程一起被 OS 收掉，退出路径上不多一个会崩的点。
OverlayWindow& g_overlay = *new OverlayWindow();

void DrawOverlayText(HDC dc, const RECT& client, const std::wstring& text) {
  if (text.empty()) {
    return;
  }
  HGDIOBJ previous = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, kOverlayText);
  // 多行文本：先量高度再垂直居中（DT_VCENTER 只对单行有效）。
  RECT measure = client;
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &measure,
            DT_CALCRECT | DT_CENTER | DT_NOPREFIX | DT_WORDBREAK);
  const int text_height = measure.bottom - measure.top;
  RECT target = client;
  target.top = client.top + ((client.bottom - client.top) - text_height) / 2;
  if (target.top < client.top) {
    target.top = client.top;
  }
  target.bottom = target.top + text_height;
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &target,
            DT_CENTER | DT_NOPREFIX | DT_WORDBREAK);
  SelectObject(dc, previous);
}

// 图片加载失败：打一行日志（不静默），画面保持纯黑。
void LogImageFailure(const std::wstring& path, HRESULT hr) {
  if (g_overlay.image_failure_logged.exchange(true)) {
    return;
  }
  const std::string utf8 = win::Utf8FromWide(path);
  std::fprintf(stderr, "privacy_screen image_fallback path=%s hr=0x%08lX\n",
               utf8.empty() ? "?" : utf8.c_str(), static_cast<unsigned long>(hr));
  std::fflush(stderr);
}

// WIC 解码本地图片（PNG/JPG）并居中按比例缩放绘制。返回 false = 加载/解码失败
// （画面保持纯黑）。只读本地文件，不做网络拉取。
bool DrawPrivacyImage(HDC dc, const RECT& client, const std::wstring& path) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                          WICDecodeMetadataCacheOnLoad, &decoder);
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, &frame);
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  UINT width = 0;
  UINT height = 0;
  hr = frame->GetSize(&width, &height);
  if (FAILED(hr) || width == 0 || height == 0) {
    LogImageFailure(path, FAILED(hr) ? hr : E_FAIL);
    return false;
  }
  ComPtr<IWICFormatConverter> converter;
  hr = factory->CreateFormatConverter(&converter);
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR,
                             WICBitmapDitherTypeNone, nullptr, 0.0,
                             WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  const UINT stride = width * 4;
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(stride) * height);
  hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
  if (FAILED(hr)) {
    LogImageFailure(path, hr);
    return false;
  }
  const int client_width = client.right - client.left;
  const int client_height = client.bottom - client.top;
  const session::PrivacyImageRect rect = session::FitPrivacyImageRect(
      width, height, static_cast<std::uint32_t>(client_width),
      static_cast<std::uint32_t>(client_height));
  if (rect.width == 0 || rect.height == 0) {
    return false;
  }
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = static_cast<LONG>(width);
  info.bmiHeader.biHeight = -static_cast<LONG>(height);
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  SetStretchBltMode(dc, HALFTONE);
  SetBrushOrgEx(dc, 0, 0, nullptr);
  StretchDIBits(dc, client.left + rect.x, client.top + rect.y,
                static_cast<int>(rect.width), static_cast<int>(rect.height), 0, 0,
                static_cast<int>(width), static_cast<int>(height), pixels.data(), &info,
                DIB_RGB_COLORS, SRCCOPY);
  return true;
}

void PaintOverlay(HWND hwnd) {
  PAINTSTRUCT paint{};
  HDC dc = BeginPaint(hwnd, &paint);
  if (dc == nullptr) {
    return;
  }
  RECT client{};
  GetClientRect(hwnd, &client);
  FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));

  std::wstring text;
  std::wstring image_path;
  {
    std::lock_guard<std::mutex> guard(g_overlay.content_mutex);
    text = g_overlay.content_text;
    image_path = g_overlay.content_image;
  }
  // 内容优先级与失败回退走 common 的共享口径（SelectPrivacyScreenContentMode /
  // FallbackPrivacyScreenContentMode）：单测钉的就是生产实际调用的这一份，不再内联重写。
  // 图片加载失败按共享口径回退（当前是默认纯黑，不是自定义文本），失败日志由 DrawPrivacyImage 打。
  session::PrivacyScreenContent content;
  content.text = win::Utf8FromWide(text);
  content.image_path = win::Utf8FromWide(image_path);
  session::PrivacyScreenContentMode mode = session::SelectPrivacyScreenContentMode(content);
  if (mode == session::PrivacyScreenContentMode::Image &&
      !DrawPrivacyImage(dc, client, image_path)) {
    mode = session::FallbackPrivacyScreenContentMode();
  }
  if (mode == session::PrivacyScreenContentMode::Text) {
    DrawOverlayText(dc, client, text);
  }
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

// 覆盖范围（schema_rev 38 预留接口）：monitor_ids 非空 = 只遮这些显示器 id。
// **当前实现忽略列表、恒覆盖整块虚拟桌面**（多显示器选择本批只留接口不实现）。
void CoverVirtualDesktop(HWND hwnd, const std::vector<std::uint32_t>& monitor_ids) {
  (void)monitor_ids;  // 预留，未实现：后续按显示器 id 取矩形并合并/分窗覆盖
  const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void ShowOverlayNow(HWND hwnd) {
  CoverVirtualDesktop(hwnd, {});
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
        CoverVirtualDesktop(hwnd, {});
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      return 0;
    case kMsgInstallInputBlock: {
      DWORD error = 0;
      const bool installed = InstallInputBlockHooks(&error);
      g_overlay.input_blocked.store(installed);
      g_overlay.input_block_error.store(installed ? 0 : error);
      return installed ? 1 : 0;
    }
    case kMsgUninstallInputBlock:
      UninstallInputBlockHooks();
      g_overlay.input_blocked.store(false);
      g_overlay.input_block_error.store(0);
      return 1;
    case WM_CLOSE:
      ::DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      ::PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

void RunOverlayThread(std::shared_ptr<AttemptThread> attempt) {
  // 线程级 DPI 感知：不设的话，125%/150% 缩放的机器上 GetSystemMetrics 给的是逻辑像素，
  // 窗口只能盖住屏幕的一部分（右下角会漏出真实画面）。
  (void)SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  // WIC 解码需要 COM（遮罩线程自己初始化/反初始化，不依赖调用方线程的套间）。
  const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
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
    attempt->MarkReady();
    return;
  }
  if (attempt->stop_requested()) {
    ::DestroyWindow(hwnd);
    attempt->MarkReady();
    return;
  }
  g_overlay.hwnd.store(hwnd);
  attempt->MarkReady();

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  // 线程退出前撤钩子：低级钩子随安装线程消失，但显式撤掉并清状态，避免状态机读到
  // 「还装着」的陈旧值。
  UninstallInputBlockHooks();
  g_overlay.input_blocked.store(false);
  g_overlay.input_block_error.store(0);
  if (IsWindow(hwnd) != FALSE) {
    ::DestroyWindow(hwnd);
  }
  g_overlay.hwnd.store(nullptr);
  if (SUCCEEDED(com_hr)) {
    CoUninitialize();
  }
}

// 收掉当前遮罩线程（失败重试 / 线程已退出但未 join 时）。带超时兜底：线程卡在
// CreateWindowExW 里时不能把会话线程一起挂死；g_overlay 是进程级泄漏对象，detach 安全，
// attempt 的 stop 标志保证旧线程回来也不会再发布 hwnd。
void StopOverlayThread() {
  if (g_overlay.attempt) {
    const HWND hwnd = g_overlay.hwnd.load();
    g_overlay.attempt->Stop([hwnd] {
      if (hwnd != nullptr) {
        ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
      }
    }, 1000);
  }
  g_overlay.attempt.reset();
  // 线程已停：低级钩子随线程消失，状态机不许再读到「还装着」。
  g_overlay.input_blocked.store(false);
  g_overlay.input_block_error.store(0);
}

// 在遮罩线程上装/撤低级钩子（同步 SendMessage）。返回 true = 钩子实际装着。
// 低级钩子要求安装它的线程泵消息，所以不能在会话线程上直接 SetWindowsHookEx。
bool SetInputBlockOnOverlayThread(HWND hwnd, bool block) {
  if (hwnd == nullptr) {
    return false;
  }
  if (block) {
    const LRESULT result = SendMessageW(hwnd, kMsgInstallInputBlock, 0, 0);
    return result != 0 && g_overlay.input_blocked.load();
  }
  SendMessageW(hwnd, kMsgUninstallInputBlock, 0, 0);
  return false;
}

// 启动遮罩线程并等它建好窗口（或失败）。返回 false 时 last_error 有原因。
bool EnsureOverlayWindow() {
  if (g_overlay.hwnd.load() != nullptr) {
    return true;
  }
  if (g_overlay.attempt) StopOverlayThread();
  g_overlay.last_error.store(0);
  auto attempt = std::make_shared<AttemptThread>();
  g_overlay.attempt = attempt;
  if (!attempt->Start([attempt](AttemptThread&) { RunOverlayThread(attempt); })) {
    g_overlay.attempt.reset();
    g_overlay.last_error.store(ERROR_NOT_ENOUGH_MEMORY);
    return false;
  }
  // 5s 上限：建窗口是本地调用，正常在毫秒级返回。等不到就按失败处理，免得一个坏掉的
  // 桌面把会话线程挂死——那看起来会像「点了隐私屏，整个远程卡住」。
  const bool ready = attempt->WaitReady(5000);
  if (!ready || g_overlay.hwnd.load() == nullptr) {
    if (g_overlay.last_error.load() == 0) {
      g_overlay.last_error.store(ready ? ERROR_NOT_READY : ERROR_TIMEOUT);
    }
    StopOverlayThread();
    return false;
  }
  return true;
}


// ---------------------------------------------------------------------------
// 会话锁状态观察（schema_rev 13）
// ---------------------------------------------------------------------------
//
// 为什么优先用系统通知而不是轮询：WTS_SESSION_LOCK/UNLOCK 是系统在**切换的那一刻**推过来的，
// 轮询最快也要等一个周期。而锁屏状态最怕的就是「迟一个周期」——客户端在错误的时刻给错提示，
// 用户会照着提示去做一件做不到的事。
// 为什么还必须留轮询：WTSRegisterSessionNotification 在某些会话/上下文里会失败，没有兜底
// 就等于「不知道」，而「不知道」在会话层会被迫变成猜。宁可慢 500ms，也不能没有。
// 为什么初始状态要查而不是等通知：通知只在**变化**时来，会话刚建立时没有变化，
// 客户端拿到的第一个状态必须是查出来的真值。

constexpr wchar_t kWatchClass[] = L"NYCDeskSessionWatchWindow";
constexpr UINT_PTR kPollTimerId = 0x4C53;  // 'LS'
constexpr UINT kPollIntervalMs = 500;

struct LockWatch {
  std::atomic<HWND> hwnd{nullptr};
  std::atomic<bool> polling{false};
  // 初始状态是否查成功了。查询失败时这条通道给不出真话，WatchLockState 据此退回
  // NotSupported，而不是把「查不到」当成「解锁」推给客户端。
  std::atomic<bool> initial_known{false};
  // 轮询兜底的「解锁」连续读数（见 ReportCurrentLocked）。
  std::atomic<int> unlock_streak{0};
  HANDLE ready{nullptr};
  std::thread thread;
  std::mutex mutex;
  std::shared_ptr<session::SessionControlBackend::LockStateListener> listener;
};

// 与遮罩窗口同一条纪律：这个对象里有 std::thread，作为全局对象析构会在进程收尾时
// terminate 一条还活着的线程。走进程级泄漏，线程与窗口跟进程一起被 OS 收掉。
LockWatch& g_watch = *new LockWatch();

// 读一次「此刻这台机器的会话是不是锁着」。
//
// 判据只有一份（unlock_service 的平台层，session_lock_win.cpp）：前台是锁屏界面 ‖ 输入桌面
// 已经叫 Winlogon ‖ 目标会话里 LogonUI 存活。三条事实各自的「能证明什么」写在那里 ——
// 宿主是**非提权**进程，`OpenDesktop(Winlogon)` / `ProcessIdToSessionId(SYSTEM 进程)` 实测都被拒，
// 只有「前台窗口的 PID 属于 LockApp/LogonUI」这一条它读得到（而它天然按会话划分）。
// **不再**读 WTSSessionInfoEx 的 SessionFlags：实测记录互相矛盾（NYCD-322 两种状态读到 0，
// 本批解锁态读到 1），只留作日志证据。
// 通知（WM_WTSSESSION_CHANGE）仍然是快路径，但初始值与轮询兜底问的是同一份判据。
bool QuerySessionLocked(bool* locked, DWORD* os_error) {
  const DWORD session_id = WTSGetActiveConsoleSessionId();
  if (session_id == 0xFFFFFFFF) {
    if (os_error != nullptr) {
      *os_error = ERROR_NO_SUCH_LOGON_SESSION;
    }
    return false;
  }
  std::string detail;
  const unlock::SessionLockState state = unlock::QuerySessionLock(static_cast<int>(session_id), &detail);
  if (state == unlock::SessionLockState::Unknown) {
    // 「不知道」不是「没锁」：会话层据此保持「不自动复原」，宁可停在旧值也不谎报解锁。
    if (os_error != nullptr) {
      *os_error = ERROR_INVALID_DATA;
    }
    return false;
  }
  *locked = state == unlock::SessionLockState::Locked;
  return true;
}

void ReportLocked(bool locked) {
  std::shared_ptr<session::SessionControlBackend::LockStateListener> listener;
  {
    std::lock_guard<std::mutex> guard(g_watch.mutex);
    listener = g_watch.listener;
  }
  // listener 可能在 Unwatch 时被清掉（观察者已经不要了），此时什么都不做：
  // 回调一个空壳是安全的，回调一个已销毁的监视器才是崩溃。
  if (listener && *listener) {
    (*listener)(locked);
  }
}

// 轮询兜底：**不许**把已知的 Locked 翻回 Unlocked。
//
// 「没锁」的证据来自前台窗口（用户自己的窗口在前台）。用户刚点下锁屏、或刚输完密码的那一瞬间，
// 前台可能还是上一条窗口 —— 一次读数不足以推翻通知推来的 Locked。所以解锁要连续两次
// （≥1 个周期）读数一致才上报；锁定方向相反，一次就报（「锁着」是保守方向，早报无害）。
void ReportCurrentLocked() {
  bool locked = false;
  if (!QuerySessionLocked(&locked, nullptr)) {
    g_watch.unlock_streak.store(0);
    return;
  }
  if (locked) {
    g_watch.unlock_streak.store(0);
    ReportLocked(true);
    return;
  }
  const int streak = g_watch.unlock_streak.load() + 1;
  g_watch.unlock_streak.store(streak);
  if (streak >= 2) {
    g_watch.unlock_streak.store(0);
    ReportLocked(false);
  }
}


LRESULT CALLBACK WatchProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_WTSSESSION_CHANGE:
      if (wparam == WTS_SESSION_LOCK) {
        ReportLocked(true);
        return 0;
      }
      if (wparam == WTS_SESSION_UNLOCK) {
        ReportLocked(false);
        return 0;
      }
      return 0;
    case WM_TIMER:
      if (wparam == kPollTimerId) {
        ReportCurrentLocked();
        return 0;
      }
      break;
    case WM_CLOSE:
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

void RunWatchThread() {
  (void)SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HINSTANCE instance = GetModuleHandleW(nullptr);
  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = WatchProc;
  window_class.hInstance = instance;
  window_class.lpszClassName = kWatchClass;
  RegisterClassExW(&window_class);  // 已注册（第二次进会话）返回 0，可忽略

  // 隐藏的顶层窗口，不是 message-only：WTSRegisterSessionNotification 要一个属于当前会话
  // 的窗口句柄，而 message-only 窗口不走系统广播路径（WM_WTSSESSION_CHANGE 由系统送进来），
  // 拿它登记等于把通知通道建在一条不送信的地址上。
  const HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kWatchClass, L"NYCDesk session watch",
                                    WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
  if (hwnd == nullptr) {
    SetEvent(g_watch.ready);
    return;
  }
  g_watch.hwnd.store(hwnd);

  // 顺序刻意是先登记、再查初始状态：反过来会出现一个「登记还没生效、初始状态已经查完」的
  // 空窗，恰好在这几毫秒里锁屏的话，客户端拿到的第一个状态就是错的，而且再也没有第二次
  // 通知来纠正（那次变化已经被空窗吃掉了）。
  if (!WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION)) {
    g_watch.polling.store(true);
    SetTimer(hwnd, kPollTimerId, kPollIntervalMs, nullptr);
  }

  bool locked = false;
  if (QuerySessionLocked(&locked, nullptr)) {
    g_watch.initial_known.store(true);
    ReportLocked(locked);
  }
  SetEvent(g_watch.ready);

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  WTSUnRegisterSessionNotification(hwnd);
  KillTimer(hwnd, kPollTimerId);
  DestroyWindow(hwnd);
  g_watch.hwnd.store(nullptr);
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

  Status SetPrivacyScreen(bool enabled, bool block_input,
                          session::PrivacyScreenResult* result) override {
    session::PrivacyScreenResult local{};
    session::PrivacyScreenResult* out = result != nullptr ? result : &local;
    *out = session::PrivacyScreenResult{};
    if (!EnsureOverlayWindow()) {
      out->outcome = session::PrivacyScreenOutcome::Failed;
      out->os_error = g_overlay.last_error.load();
      out->input_blocked = false;
      g_overlay.input_blocked.store(false);
      return Status::Internal;
    }
    const HWND hwnd = g_overlay.hwnd.load();
    if (enabled) {
      // 同值重复开启是幂等的：重量一次位置再显示，不叠加第二个窗口。
      ShowOverlayNow(hwnd);
      // 本地键鼠钩子：enabled=true 且 block_input=true 才装；block_input=false 时撤掉
      // （从 true 改 false 只撤钩子，遮罩保留）。
      const bool installed = SetInputBlockOnOverlayThread(hwnd, block_input);
      out->input_blocked = installed;
      if (!installed && block_input) {
        out->os_error = g_overlay.input_block_error.load();
      }
      if (g_overlay.capture_excluded.load()) {
        out->outcome = session::PrivacyScreenOutcome::Applied;
        return Status::Ok;
      }
      // 遮罩确实上屏了，但排除失败：本机黑、远端也黑。这是**降级**，必须如实上报。
      out->outcome = session::PrivacyScreenOutcome::Degraded;
      out->os_error = g_overlay.last_error.load();
      return Status::Ok;
    }
    // enabled=false：撤遮罩 + 撤钩子（无论请求里 block_input 是什么）。
    SetInputBlockOnOverlayThread(hwnd, false);
    HideOverlayNow(hwnd);
    out->input_blocked = false;
    out->outcome = session::PrivacyScreenOutcome::Applied;
    return Status::Ok;
  }

  void SetPrivacyScreenContent(const session::PrivacyScreenContent& content) override {
    std::lock_guard<std::mutex> guard(g_overlay.content_mutex);
    g_overlay.content_text = win::WideFromUtf8(content.text);
    g_overlay.content_image = win::WideFromUtf8(content.image_path);
    g_overlay.image_failure_logged.store(false);
    const HWND hwnd = g_overlay.hwnd.load();
    if (hwnd != nullptr) {
      InvalidateRect(hwnd, nullptr, TRUE);
    }
  }

  Status WatchLockState(session::SessionControlBackend::LockStateListener listener) override {
    {
      std::lock_guard<std::mutex> guard(g_watch.mutex);
      g_watch.listener =
          std::make_shared<session::SessionControlBackend::LockStateListener>(std::move(listener));
    }
    if (g_watch.hwnd.load() != nullptr) {
      // 已经在看：只换监听者，不重开一条线程。两条消息循环抢同一个窗口类是最难查的一类
      // 故障（症状是通知时有时无，且只在第二次进会话时出现）。
      return Status::Ok;
    }
    if (g_watch.thread.joinable()) {
      // 线程还在但窗口没了：不重开（理由同上），如实说没有通道。
      return Status::Internal;
    }
    if (g_watch.ready == nullptr) {
      g_watch.ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (g_watch.ready == nullptr) {
        return Status::Internal;
      }
    }
    g_watch.initial_known.store(false);
    g_watch.polling.store(false);
    g_watch.thread = std::thread(RunWatchThread);
    const DWORD waited = WaitForSingleObject(g_watch.ready, 5000);
    const bool window_ready = waited == WAIT_OBJECT_0 && g_watch.hwnd.load() != nullptr;
    if (!window_ready || !g_watch.initial_known.load()) {
      // 建不出窗口、或者查不到初始状态 —— 两种都不许假装「有通道」：会话层会据此打降级，
      // 客户端保持「不自动复原」。停掉线程，免得留下一条永远不上报的循环。
      StopWatchThread();
      return Status::NotSupported;
    }
    return Status::Ok;
  }

  bool LockStateWatchPolls() const override { return g_watch.polling.load(); }

  void UnwatchLockState() override { StopWatchThread(); }

  // 远程解锁（schema_rev 14）：宿主 -> 本机 SYSTEM 助手服务 -> 目标会话里的助手进程。
  //
  // 为什么这条路径不自己做输入：锁屏界面在 Winlogon 安全桌面上，普通会话进程既开不了
  // 那个桌面也没有 SYSTEM 令牌。宿主在这里能做的最有价值的事，是**把口令锁在一条已经
  // 认证过的本机管道里**（HMAC + 管道 ACL + 会话令牌校验），并且如实翻译结论。
  session::UnlockResult UnlockSession(const std::string& password, std::string* detail) override {
    // 手动解锁与自动解锁共用一把进程级闸门：两条路径最终都是「在安全桌面上 SendInput」，
    // 交错起来就是同一个口令被拆成两截打进登录框。**用 try_lock 而不是阻塞等**：
    // 等自动尝试（最坏 30 s）会把会话线程卡住，主控端看到的是画面/输入全停。
    std::unique_lock<std::mutex> gate(g_unlock_gate, std::try_to_lock);
    if (!gate.owns_lock()) {
      SetDetail(detail, "已有一次解锁正在进行（自动或手动），请稍后重试");
      // Busy 而不是 Failed：这次没有真的执行，不能让自动解锁把它记成一次失败。
      return session::UnlockResult::Busy;
    }
    return UnlockSessionLocked(password, detail);
  }

  session::UnlockServiceState QueryUnlockService() override {
    const unlock::ServiceStatusInfo info = unlock::QueryServiceState(unlock::kServiceName);
    session::UnlockServiceState state;
    state.installed = info.state != unlock::ServiceState::NotInstalled;
    state.running = info.state == unlock::ServiceState::Running;
    // 可用 = 在跑 + 有交互会话。服务在跑但没人登录时，解锁无处落地，如实说。
    state.available = state.running && unlock::UnlockTargetSession() >= 0;
    state.reason = info.reason;
    if (state.running && !state.available) {
      state.reason = "远程解锁服务在运行，但当前没有交互会话（无人登录）";
    }
    return state;
  }

  Status SetUnlockServiceEnabled(bool enabled, session::UnlockServiceState* state) override {
    session::UnlockServiceState local;
    session::UnlockServiceState* out = state != nullptr ? state : &local;
    *out = session::UnlockServiceState{};
    unlock::ServiceStatusInfo info;
    const Status status = enabled ? unlock::StartService(unlock::kServiceName, &info)
                                  : unlock::StopService(unlock::kServiceName, &info);
    out->installed = info.state != unlock::ServiceState::NotInstalled;
    out->running = info.state == unlock::ServiceState::Running;
    out->available = out->running && unlock::UnlockTargetSession() >= 0;
    out->reason = info.reason;
    return status;
  }


  session::LockScreenChannel* lock_screen() override { return unlock::LockScreenChannelInstance(); }

  // 自动解锁（功能 2）：三次转发。事实与动作都在解锁库里，平台层只把「服务此刻能不能
  // 执行一次解锁」这个本层才知道的值传进去（见 nycdesk/unlock/auto_unlock_win.hpp 的理由）。
  session::AutoUnlockState QueryAutoUnlock() override {
    return unlock::QueryStoredAutoUnlockState(QueryUnlockService().available, nullptr);
  }

  session::UnlockResult AutoUnlockSession(std::string* detail) override {
    using namespace session;
    std::string password;
    const Status loaded = unlock::LoadStoredAutoUnlockPassword(&password, detail);
    if (!IsOk(loaded)) {
      // NotFound = 没开/没学过：这是「不该试」，与服务坏掉要分开。
      return loaded == Status::NotFound ? UnlockResult::Disabled : UnlockResult::Failed;
    }
    // 与手动解锁共用同一把闸门，且不阻塞：手动那次正在进行时，这轮自动尝试直接跳过，
    // 不排队（排队会让「用户已经在输密码」之后又冒出一次自动注入）。
    std::unique_lock<std::mutex> gate(g_unlock_gate, std::try_to_lock);
    if (!gate.owns_lock()) {
      unlock::ZeroizeString(&password);
      SetDetail(detail, "手动解锁正在进行，自动尝试已跳过");
      // Busy：跳过不是失败，策略不会把它算进「连续失败」的预算。
      return UnlockResult::Busy;
    }
    const UnlockResult result = UnlockSessionLocked(password, detail);
    // 明文只活到这一行为止：注入那一步已经把它送进管道，这里不再需要它。
    unlock::ZeroizeString(&password);
    return result;
  }

  Status LearnAutoUnlockPassword(const std::string& password, std::string* detail,
                                  bool* learned) override {
    return unlock::LearnAutoUnlockPasswordToStore(password, detail, learned);
  }

  void SetAutoUnlockCredentialStale(bool stale) override { unlock::MarkAutoUnlockStale(stale); }

 private:
  session::UnlockResult UnlockSessionLocked(const std::string& password, std::string* detail) {
    using namespace session;
    // 上膛桌面看门狗：这次尝试会把输入桌面切到 Winlogon，而恢复动作在锁屏态必然失败
    // （2026-12-22 P0 黑屏）。10 分钟足够覆盖「用户过一会儿才在本机解锁」。
    unlock::ArmDesktopRestore(10u * 60u * 1000u);
    if (password.empty()) {
      SetDetail(detail, "口令为空");
      return UnlockResult::WrongPassword;
    }
    // 服务停着就没人接管道：这是「用户关掉了远程解锁」，不是链路故障，更不是口令问题。
    // 必须在连接之前判掉——否则一次连接超时会被界面显示成「密码可能错了」。
    const session::UnlockServiceState service = QueryUnlockService();
    if (!service.installed) {
      SetDetail(detail, "远程解锁服务未安装：以管理员运行一次 install-service.cmd");
      return UnlockResult::Unavailable;
    }
    if (!service.running) {
      // 原因原样带上 SCM 那一句：可能是「已停止」，也可能是「没有查询权限（需要管理员
      // 重新授权）」——两者的下一步动作不同，用一句通用文案会把后者掩盖成前者。
      SetDetail(detail, service.reason.empty()
                            ? std::string("远程解锁服务未运行：在设置里打开「远程解锁」后重试")
                            : std::string("远程解锁服务未运行：") + service.reason);
      return UnlockResult::Disabled;
    }
    unlock::HmacKey key;
    const int target = unlock::UnlockTargetSession();
    if (target < 0) {
      SetDetail(detail, "当前没有交互会话，远程解锁无处落地");
      return UnlockResult::Unavailable;
    }
    if (!nycdesk::IsOk(unlock::LoadOrCreateSessionKey(target, &key, detail))) {
      return UnlockResult::Unavailable;
    }
    std::unique_ptr<unlock::PipeTransport> transport = unlock::CreateNamedPipeTransport(target);
    unlock::UnlockClient client(transport.get(), key);
    // 超时覆盖「服务起助手进程 + 输入口令 + 等 WTS 报解锁」。助手内部自己等 9s，
    // 这里留足余量：比助手早放弃只会把「其实解锁成功了」报成超时。
    const unlock::ClientResult result = client.Unlock(password, 30000);
    return TranslateUnlockResult(result, detail);
  }

  // 服务端的结论 -> 协议结论。分类**按白名单**逐条对：任何一个新状态落到 default 里
  // 都必须变成「失败」而不是「已解锁」（这里最贵的一种错法是把没解锁说成解锁）。
  static session::UnlockResult TranslateUnlockResult(const unlock::ClientResult& result,
                                                     std::string* detail) {
    using namespace session;
    SetDetail(detail, result.detail);
    switch (result.outcome) {
      case unlock::ClientOutcome::Ok:
        return UnlockResult::Unlocked;
      case unlock::ClientOutcome::ServiceUnavailable:
        return UnlockResult::Unavailable;
      case unlock::ClientOutcome::AuthenticationFailed:
        // 密钥不一致：本机这条通道不可信，绝不能降级或重试。用户能做的只有重装/重配。
        SetDetail(detail, "助手服务拒绝认证（会话密钥不一致）");
        return UnlockResult::Failed;
      case unlock::ClientOutcome::Rejected:
        switch (result.ack) {
          case unlock::AckStatus::WrongPassword:
            return UnlockResult::WrongPassword;
          case unlock::AckStatus::NotLocked:
            return UnlockResult::NotLocked;
          case unlock::AckStatus::Unavailable:
          case unlock::AckStatus::UnsupportedDesktop:
            return UnlockResult::Unavailable;
          case unlock::AckStatus::Busy:
            // 服务的注入槽被锁屏画面输入占着：这一次没执行。计成失败会让自动解锁
            // 白白吃掉连续失败预算（AutoUnlockAttemptFor 把 Busy 归 Skipped）。
            return UnlockResult::Busy;
          default:
            return UnlockResult::Failed;
        }
      case unlock::ClientOutcome::BadResponse:
        SetDetail(detail, "助手服务回了无法识别的响应");
        return UnlockResult::Failed;
      case unlock::ClientOutcome::TransportError:
        // 链路在注入过程中断了：**结果未知**，不猜成已解锁（口令可能已经打进去了）。
        SetDetail(detail, "解锁结果未知（与助手服务的链路中断）");
        return UnlockResult::Failed;
    }
    return UnlockResult::Failed;
  }

  // 平台层各处都要写一句原因；写成一处，避免每个分支自己拼。
  static void SetDetail(std::string* detail, const std::string& text) {
    if (detail != nullptr) {
      *detail = text;
    }
  }

  // 停线程并等它退出。**必须 join**：Unwatch 返回后会话层就可能销毁监视器，而那条线程
  // 手里还握着它的 this。少 join 一次 = 偶发的 use-after-free（只在锁屏那一刻爆发）。
  static void StopWatchThread() {
    if (g_watch.thread.joinable()) {
      const HWND hwnd = g_watch.hwnd.load();
      if (hwnd != nullptr) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
      }
      g_watch.thread.join();
    }
    {
      std::lock_guard<std::mutex> guard(g_watch.mutex);
      g_watch.listener.reset();
    }
    g_watch.polling.store(false);
    g_watch.initial_known.store(false);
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
