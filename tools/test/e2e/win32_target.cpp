// 受控注入目标窗口（E2E 验收用，不进产品）。
//
// 为什么需要它：真实注入会往**当前前台窗口**发事件，验收必须有一个「已知坐标 + 可观测状态」
// 的窗口来接收，否则既量不出效果，也可能打进用户自己的窗口。本程序把状态变化写成
// 逐行 JSON（事件日志）与快照（state.json），外部脚本只读文件就能判定，不靠截图与目测。
//
// 覆盖四项可观测语义：
//   单击 —— 按钮 TARGET 的标题在 OFF/ON 之间切换，clickCount 递增；
//   拖动 —— 按住标题栏拖动后窗口矩形变化（WM_WINDOWPOSCHANGED 记 rect）；
//   滚轮 —— 顶部条带上的 WOFF 累积滚动格数，WM_MOUSEWHEEL 记 delta 与结果；
//   键盘 —— EDIT 控件的文本（EN_CHANGE 记录全文）。
//
// 用法：win32_target.exe --log <events.jsonl> [--state <state.json>] [--place]
//   --place 让窗口铺满主屏并置顶：注入坐标落在屏幕任何位置都命中本窗口，
//   这是「不误伤用户其它窗口」的前提。

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <imm.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

constexpr wchar_t kClassName[] = L"NYCDESK_E2E_TARGET_CLASS";
constexpr wchar_t kTitle[] = L"NYCDESK-E2E-TARGET";
constexpr int kButtonId = 1001;
constexpr int kEditId = 1002;
constexpr UINT kMsgReset = WM_APP + 1;
constexpr UINT kMsgDump = WM_APP + 2;

FILE* g_events = nullptr;
std::string g_state_path;
HWND g_window = nullptr;
HWND g_button = nullptr;
HWND g_edit = nullptr;

int g_clicks = 0;
bool g_button_on = false;
int g_wheel_notches = 0;
LONG g_rect_left = 0;
LONG g_rect_top = 0;
LONG g_rect_right = 0;
LONG g_rect_bottom = 0;
bool g_foreground = false;

// 与 host 侧 input_rx 的 at_us 同一个时间轴（system_clock 纪元微秒），
// 这样「host 解码完成 → 本窗口处理完该事件」可以直接相减，不需要跨进程校时。
std::uint64_t NowUs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

void WriteEvent(const char* kind, const std::string& extra) {
  if (g_events == nullptr) {
    return;
  }
  std::fprintf(g_events, "{\"t_us\":%llu,\"ev\":\"%s\"%s}\n",
               static_cast<unsigned long long>(NowUs()), kind,
               extra.empty() ? "" : ("," + extra).c_str());
  std::fflush(g_events);
}

void CaptureRect() {
  if (g_window == nullptr) {
    return;
  }
  RECT rect{};
  ::GetWindowRect(g_window, &rect);
  g_rect_left = rect.left;
  g_rect_top = rect.top;
  g_rect_right = rect.right;
  g_rect_bottom = rect.bottom;
}

std::string EditText() {
  if (g_edit == nullptr) {
    return std::string();
  }
  const int length = ::GetWindowTextLengthA(g_edit);
  std::string text(static_cast<std::size_t>(length) + 1, '\0');
  ::GetWindowTextA(g_edit, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(length));
  return text;
}

void DumpState() {
  if (g_state_path.empty()) {
    return;
  }
  CaptureRect();
  g_foreground = ::GetForegroundWindow() == g_window;
  std::FILE* out = std::fopen(g_state_path.c_str(), "wb");
  if (out == nullptr) {
    return;
  }
  const std::string text = EditText();
  std::fprintf(out,
               "{\"t_us\":%llu,\"hwnd\":%llu,\"clicks\":%d,\"button\":\"%s\",\"wheel_notches\":%d,"
               "\"edit\":\"%s\",\"foreground\":%s,\"rect\":[%ld,%ld,%ld,%ld]}\n",
               static_cast<unsigned long long>(NowUs()),
               static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_window)),
               g_clicks, g_button_on ? "ON" : "OFF", g_wheel_notches, text.c_str(),
               g_foreground ? "true" : "false", g_rect_left, g_rect_top, g_rect_right,
               g_rect_bottom);
  std::fclose(out);
}

// 前台抢回：Windows 只允许「当前前台进程 / 刚收到输入」的进程调用 SetForegroundWindow，
// 后台进程直接调用会被静默忽略。AttachThreadInput 到前台线程后调用是标准解法，
// 否则测试窗口在后面被抢焦点时，注入的点击会落到别人的窗口里 —— 这是本测试唯一
// 可能误伤用户桌面的路径，必须掐死。
void ForceForeground(HWND window) {
  const DWORD foreground_thread =
      ::GetWindowThreadProcessId(::GetForegroundWindow(), nullptr);
  const DWORD self_thread = ::GetCurrentThreadId();
  bool attached = false;
  if (foreground_thread != 0 && foreground_thread != self_thread) {
    attached = ::AttachThreadInput(self_thread, foreground_thread, TRUE) != FALSE;
  }
  ::SetForegroundWindow(window);
  ::SetActiveWindow(window);
  ::BringWindowToTop(window);
  ::SetFocus(window);
  if (attached) {
    ::AttachThreadInput(self_thread, foreground_thread, FALSE);
  }
}

void PlaceWindow() {
  const int width = ::GetSystemMetrics(SM_CXSCREEN);
  const int height = ::GetSystemMetrics(SM_CYSCREEN);
  ::SetWindowPos(g_window, HWND_TOPMOST, 0, 0, width, height, SWP_SHOWWINDOW);
  ForceForeground(g_window);
  // 键盘焦点给 EDIT：注入的字符要落到一个「读得回来」的控件上。
  // 按钮被点击后会抢走焦点，所以每次复位（kMsgReset）都重新把焦点放回 EDIT ——
  // 这就是真人「点一下输入框再打字」的可观测等价物。
  if (g_edit != nullptr) {
    ::SetFocus(g_edit);
  }
  CaptureRect();
  DumpState();
}

void PaintScrollStrip(HDC dc, const RECT& client) {
  RECT strip{0, 0, client.right, 160};
  HBRUSH back = ::CreateSolidBrush(RGB(24, 30, 40));
  ::FillRect(dc, &strip, back);
  ::DeleteObject(back);

  wchar_t label[128];
  std::swprintf(label, 128, L"WHEEL NOTCHES = %d", g_wheel_notches);
  ::SetBkMode(dc, TRANSPARENT);
  ::SetTextColor(dc, RGB(230, 240, 255));
  HFONT font = ::CreateFontW(-48, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH, L"Segoe UI");
  HGDIOBJ old = ::SelectObject(dc, font);
  ::TextOutW(dc, 24, 40, label, static_cast<int>(std::wcslen(label)));
  ::SelectObject(dc, old);
  ::DeleteObject(font);
}

// EDIT 需要单独记账：它自己的按键消息不会经过顶层窗口的 WindowProc，
// 「按键到没到」只有把 EDIT 的消息也记下来才能看出来（否则只能看到「文本没变」）。
WNDPROC g_edit_proc = nullptr;

LRESULT CALLBACK EditProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_KEYDOWN || message == WM_CHAR || message == WM_SYSKEYDOWN) {
    char extra[96];
    std::snprintf(extra, sizeof(extra), "\"vk\":%u,\"ch\":%u,\"flag\":%s",
                  static_cast<unsigned>(wparam), static_cast<unsigned>(wparam),
                  message == WM_CHAR ? "char" : "keydown");
    WriteEvent(message == WM_CHAR ? "edit_char" : "edit_keydown", extra);
  }
  return ::CallWindowProcW(g_edit_proc, window, message, wparam, lparam);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_NCHITTEST: {
      // 客户区顶部 120px 也当作标题栏：系统标题栏只有 ~31px 高，而远端归一坐标
      // 映射到 1080 行像素时，31px 只占 y_norm 0..287 —— 触摸滑动的最后一步常差
      // 一个插值步（~20px），点击就落到客户区，窗口不动、测试假失败。
      // 把拖拽区做成 120px 是「受控目标窗口」的合理让步：它仍然是**真的**标题栏拖拽
      // （WM_NCLBUTTONDOWN → 系统移动窗口），只是判据宽了一点。
      LRESULT hit = ::DefWindowProcW(window, message, wparam, lparam);
      if (hit == HTCLIENT) {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ::ScreenToClient(window, &point);
        if (point.y >= 0 && point.y < 120) {
          return HTCAPTION;
        }
      }
      return hit;
    }
    case WM_CREATE: {
      g_window = window;
      g_button = ::CreateWindowExA(0, "BUTTON", "OFF", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   40, 200, 260, 90, window,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kButtonId)),
                                   nullptr, nullptr);
      g_edit = ::CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "",
                                 WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, 40, 320, 760,
                                 44, window,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditId)), nullptr,
                                 nullptr);
      // 输入法关掉：这是一台中文 Windows，前台窗口若挂在某个 IME 上下文上，
      // 扫描码按键会被 IME 拿去组词（表现为「注入成功但控件里没有字符」）。
      // 受控目标窗口要的是**可判定的**键盘目标，不是真实的用户窗口。
      ::ImmAssociateContext(g_edit, nullptr);
      g_edit_proc = reinterpret_cast<WNDPROC>(
          ::SetWindowLongPtrW(g_edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&EditProc)));
      HFONT ui = static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
      ::SendMessageA(g_button, WM_SETFONT, reinterpret_cast<WPARAM>(ui), TRUE);
      ::SendMessageA(g_edit, WM_SETFONT, reinterpret_cast<WPARAM>(ui), TRUE);
      CaptureRect();
      DumpState();
      WriteEvent("created", "\"title\":\"NYCDESK-E2E-TARGET\"");
      return 0;
    }
    case WM_LBUTTONDOWN: {
      CaptureRect();
      char extra[128];
      std::snprintf(extra, sizeof(extra), "\"x\":%d,\"y\":%d", GET_X_LPARAM(lparam),
                    GET_Y_LPARAM(lparam));
      WriteEvent("lbuttondown", extra);
      DumpState();
      return 0;
    }
    case WM_LBUTTONUP: {
      WriteEvent("lbuttonup", "");
      return 0;
    }
    case WM_MOUSEMOVE: {
      if ((wparam & MK_LBUTTON) != 0) {
        char extra[160];
        std::snprintf(extra, sizeof(extra), "\"x\":%d,\"y\":%d", GET_X_LPARAM(lparam),
                      GET_Y_LPARAM(lparam));
        WriteEvent("lbuttonmove", extra);
      }
      return 0;
    }
    case WM_MOUSEWHEEL: {
      const int raw = GET_WHEEL_DELTA_WPARAM(wparam);
      const int notches = raw / WHEEL_DELTA;
      g_wheel_notches += notches;
      char extra[128];
      std::snprintf(extra, sizeof(extra), "\"delta\":%d,\"notches\":%d,\"total\":%d", raw, notches,
                    g_wheel_notches);
      WriteEvent("wheel", extra);
      ::InvalidateRect(window, nullptr, FALSE);
      DumpState();
      return 0;
    }
    case WM_COMMAND: {
      const int id = LOWORD(wparam);
      const int code = HIWORD(wparam);
      if (id == kButtonId && code == BN_CLICKED) {
        ++g_clicks;
        g_button_on = !g_button_on;
        ::SetWindowTextA(g_button, g_button_on ? "ON" : "OFF");
        char extra[96];
        std::snprintf(extra, sizeof(extra), "\"clicks\":%d,\"caption\":\"%s\"", g_clicks,
                      g_button_on ? "ON" : "OFF");
        WriteEvent("click", extra);
        DumpState();
        return 0;
      }
      if (id == kEditId && code == EN_CHANGE) {
        const std::string text = EditText();
        char extra[1024];
        std::snprintf(extra, sizeof(extra), "\"len\":%zu,\"text\":\"%.256s\"", text.size(),
                      text.c_str());
        WriteEvent("edit_change", extra);
        DumpState();
        return 0;
      }
      return 0;
    }
    case WM_KEYDOWN:
    case WM_CHAR: {
      char extra[96];
      std::snprintf(extra, sizeof(extra), "\"vk\":%u,\"ch\":%u", static_cast<unsigned>(wparam),
                    static_cast<unsigned>(wparam));
      WriteEvent(message == WM_KEYDOWN ? "keydown" : "char", extra);
      return 0;
    }
    case WM_SETFOCUS:
      // 主窗口一拿到焦点就把焦点交给 EDIT：SetForegroundWindow 之后系统会用
      // WM_ACTIVATE 把焦点还给顶层窗口，之前那次 SetFocus(g_edit) 会被它覆盖掉
      // （表现为「按键注入成功，但 EDIT 里没字」）。在这里接管才稳定。
      WriteEvent("focus", "");
      if (g_edit != nullptr) {
        ::SetFocus(g_edit);
      }
      DumpState();
      return 0;
    case WM_KILLFOCUS:
      WriteEvent("blur", "");
      DumpState();
      return 0;
    case WM_WINDOWPOSCHANGED: {
      CaptureRect();
      char extra[160];
      std::snprintf(extra, sizeof(extra), "\"rect\":[%ld,%ld,%ld,%ld]", g_rect_left, g_rect_top,
                    g_rect_right, g_rect_bottom);
      WriteEvent("windowpos", extra);
      DumpState();
      return 0;
    }
    case kMsgReset: {
      PlaceWindow();
      WriteEvent("reset", "");
      return 0;
    }
    case kMsgDump: {
      DumpState();
      return 0;
    }
    case WM_ERASEBKGND: {
      RECT client{};
      ::GetClientRect(window, &client);
      HBRUSH back = ::CreateSolidBrush(RGB(12, 16, 22));
      ::FillRect(reinterpret_cast<HDC>(wparam), &client, back);
      ::DeleteObject(back);
      return 1;
    }
    case WM_PAINT: {
      PAINTSTRUCT paint{};
      HDC dc = ::BeginPaint(window, &paint);
      RECT client{};
      ::GetClientRect(window, &client);
      PaintScrollStrip(dc, client);
      ::EndPaint(window, &paint);
      return 0;
    }
    case WM_DESTROY:
      ::PostQuitMessage(0);
      return 0;
    default:
      return ::DefWindowProcW(window, message, wparam, lparam);
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string log_path;
  bool place = false;
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--log") == 0 && index + 1 < argc) {
      log_path = argv[++index];
    } else if (std::strcmp(argv[index], "--state") == 0 && index + 1 < argc) {
      g_state_path = argv[++index];
    } else if (std::strcmp(argv[index], "--place") == 0) {
      place = true;
    }
  }
  if (log_path.empty()) {
    std::fprintf(stderr, "用法: win32_target.exe --log <events.jsonl> [--state <state.json>] [--place]\n");
    return 2;
  }
  g_events = std::fopen(log_path.c_str(), "wb");
  if (g_events == nullptr) {
    std::fprintf(stderr, "无法写日志: %s\n", log_path.c_str());
    return 1;
  }

  // 整个线程关掉 IME，避免 IMM 把 WM_KEYDOWN 变成组词而不是 WM_CHAR。
  ::ImmDisableIME(0);

  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.style = CS_HREDRAW | CS_VREDRAW;
  window_class.lpfnWndProc = WindowProc;
  window_class.hInstance = ::GetModuleHandleW(nullptr);
  window_class.hCursor = ::LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  window_class.hbrBackground = nullptr;
  window_class.lpszClassName = kClassName;
  if (::RegisterClassExW(&window_class) == 0) {
    std::fprintf(stderr, "RegisterClassEx 失败\n");
    return 1;
  }

  HWND window = ::CreateWindowExW(WS_EX_TOPMOST, kClassName, kTitle, WS_OVERLAPPEDWINDOW,
                                  CW_USEDEFAULT, CW_USEDEFAULT, 1280, 860, nullptr, nullptr,
                                  ::GetModuleHandleW(nullptr), nullptr);
  if (window == nullptr) {
    std::fprintf(stderr, "CreateWindowEx 失败\n");
    return 1;
  }
  ::ShowWindow(window, SW_SHOW);
  ::UpdateWindow(window);
  if (place) {
    PlaceWindow();
  }
  std::printf("target hwnd=%llu log=%s\n",
              static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(window)),
              log_path.c_str());
  std::fflush(stdout);

  MSG message{};
  while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
    ::TranslateMessage(&message);
    ::DispatchMessageW(&message);
  }
  if (g_events != nullptr) {
    std::fclose(g_events);
  }
  return 0;
}
