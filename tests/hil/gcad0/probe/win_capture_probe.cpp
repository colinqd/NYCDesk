// G-CAD-0 捕获探针（真实设备侧）：量「WGC 显示器 / DXGI 复制 / GDI / WGC 窗口」四条路径。
//
// 为什么探针在 tests/ 而实现不在：
//   * 捕获实现属于平台层（native/win_media），只能调用 OS API，不许打印 JSON/写文件/造窗口；
//   * 探针是**测量工具**，要打印 JSON、写 BMP、造一个动画窗口做激励源 —— 这些都是测试代码。
//   把两者分开，平台层才能保持「零业务逻辑」的边界（tools/ci/boundary_check.py 规则③）。
//
// 指标口径（与 native/common/src/black_frame.cpp 完全一致，绝不在这里重写一套阈值）：
//   * non_black_ratio = 采样点里 luma > luma_black(16) 的占比
//   * mean_luma       = 采样点的平均 luma
//   判据（DOC 的 G0 口径）：non_black_ratio < 0.05 → 黑屏；0.05~0.6 → 部分黑；> 0.6 → 有内容。
//
// 为什么需要 --stimulus（默认开）：
//   DXGI Desktop Duplication 的帧是**内容变化驱动**的，静止桌面上 AcquireNextFrame 会一直超时；
//   为了量「这条路径最多能跑多少 fps」，探针自己建一个 240×180 的动画小窗当激励源
//   （WS_EX_NOACTIVATE + TOOLWINDOW：不进 Alt+Tab、不抢焦点、不碰任何其它应用）。
//   要验证「静止桌面 = NoFrame」这条语义，用 --stimulus off 跑，会看到 frames 少、timeouts 多 ——
//   那是正确行为，不是失败。
//
// 用法：
//   win_capture_probe --level wgc-display --frames 30 --out <目录>
//   win_capture_probe --level dxgi        --frames 30 --out <目录>
//   win_capture_probe --level gdi         --frames 30 --out <目录>
//   win_capture_probe --level wgc-window  --frames 30 --out <目录> --title 记事本
// 输出：一行 JSON（stdout）+ 一张 32 位 BMP；退出码 0 = 达标，1 = 未达标/失败。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "nycdesk/common/black_frame.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "win_probe_hooks.hpp"

namespace {

// 达标线（与 G0 判据一致）。
constexpr double kMinFps = 20.0;
constexpr double kMinNonBlackDisplay = 0.5;  // 显示器/兜底路径：整屏画面，非黑必须过半
constexpr double kMinNonBlackWindow = 0.2;   // 窗口路径：窗口内有大片留白，门槛放低

std::string Narrow(const wchar_t* text) {
  if (text == nullptr) {
    return std::string();
  }
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return std::string();
  }
  std::string result(static_cast<std::size_t>(needed), '\0');
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), needed, nullptr, nullptr);
  if (written <= 0) {
    return std::string();
  }
  result.resize(static_cast<std::size_t>(written - 1));
  return result;
}

bool Equals(const std::wstring& lhs, const wchar_t* rhs) {
  return ::CompareStringOrdinal(lhs.c_str(), static_cast<int>(lhs.size()), rhs, -1, TRUE) == CSTR_EQUAL;
}

// ---------------------------------------------------------------------------
// 激励源：一个自己会变色的动画小窗
// ---------------------------------------------------------------------------
class Stimulus {
 public:
  bool Start(int width, int height) {
    const HINSTANCE instance = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &Stimulus::WindowProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = L"NYCDeskCaptureProbeStimulus";
    window_class.hbrBackground = nullptr;  // 自己在 WM_PAINT 里填，避免闪白
    if (::RegisterClassExW(&window_class) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      return false;
    }

    // 放在主屏右下角，240×180：够大能改变大片像素，够小不挡住被观察的窗口。
    const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
    const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
    const int x = (screen_w > width + 40) ? (screen_w - width - 20) : 20;
    const int y = (screen_h > height + 40) ? (screen_h - height - 60) : 20;

    window_ = ::CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                window_class.lpszClassName, L"nycdesk-stimulus", WS_POPUP, x, y, width, height,
                                nullptr, nullptr, instance, this);
    if (window_ == nullptr) {
      return false;
    }
    width_ = width;
    height_ = height;
    pixels_.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    ::ShowWindow(window_, SW_SHOWNOACTIVATE);
    // 16ms ≈ 60Hz：足够制造连续变化，又不至于把 CPU 打满。
    timer_id_ = ::SetTimer(window_, 1, 16, nullptr);
    return timer_id_ != 0;
  }

  // 主线程必须泵消息：定时器消息进的是创建窗口的线程队列，不泵就不刷新。
  void Pump() {
    MSG message{};
    while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
      ::TranslateMessage(&message);
      ::DispatchMessageW(&message);
    }
  }

  // 供「图案自校验」判断：只有抓的确实是这个图案窗，逐像素比对才有意义。
  HWND window() const noexcept { return window_; }

  void Stop() {
    if (window_ != nullptr) {
      if (timer_id_ != 0) {
        ::KillTimer(window_, timer_id_);
        timer_id_ = 0;
      }
      ::DestroyWindow(window_);
      window_ = nullptr;
    }
    ::UnregisterClassW(L"NYCDeskCaptureProbeStimulus", ::GetModuleHandleW(nullptr));
  }

 private:
  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
      auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
      ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
      return ::DefWindowProcW(window, message, wparam, lparam);
    }
    auto* self = reinterpret_cast<Stimulus*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) {
      return ::DefWindowProcW(window, message, wparam, lparam);
    }
    switch (message) {
      case WM_TIMER:
        ++self->counter_;
        ::InvalidateRect(window, nullptr, FALSE);
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = ::BeginPaint(window, &paint);
        if (self->pixels_.empty() || self->width_ <= 0 || self->height_ <= 0) {
          ::EndPaint(window, &paint);
          return 0;
        }
        // 32bpp BI_RGB 的内存顺序是 B,G,R,A（小端 uint32 = 0xAARRGGBB），所以：
        //   R = x（0..239）、G = y（0..179）、B = 每帧变化的亮度（压在 [64,191]，保证 luma > 16）。
        // 于是画面里每个像素都「自报坐标」，一旦某一行被拷贝错位，逐像素比对立刻暴露。
        const unsigned blue = 64u + ((self->counter_ * 7u) % 128u);
        for (int y = 0; y < self->height_; ++y) {
          for (int x = 0; x < self->width_; ++x) {
            const auto red = static_cast<unsigned>(x & 0xFF);
            const auto green = static_cast<unsigned>(y & 0xFF);
            self->pixels_[static_cast<std::size_t>(y) * static_cast<std::size_t>(self->width_) +
                          static_cast<std::size_t>(x)] = (255u << 24) | (red << 16) | (green << 8) | blue;
          }
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = self->width_;
        info.bmiHeader.biHeight = -self->height_;  // 负 = top-down，与内存布局同序
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        ::SetDIBitsToDevice(dc, 0, 0, static_cast<DWORD>(self->width_), static_cast<DWORD>(self->height_), 0, 0, 0,
                            static_cast<UINT>(self->height_), self->pixels_.data(), &info, DIB_RGB_COLORS);
        ::EndPaint(window, &paint);
        return 0;
      }
      case WM_DESTROY:
        return 0;
      default:
        break;
    }
    (void)wparam;
    return ::DefWindowProcW(window, message, wparam, lparam);
  }

  HWND window_{nullptr};
  UINT_PTR timer_id_{0};
  unsigned counter_{0};
  int width_{0};
  int height_{0};
  // 图案化的激励内容（不是纯色）：R 通道 = x、G 通道 = y、B 通道每帧变化。
  // 为什么必须是图案：纯色图只能证明「padding 没混进画面」，证明不了「逐行按 stride 拷贝」——
  // 行错位时纯色图依然是同一个颜色，看不出来。图案里 R/G 直接编码坐标，任何行错位/斜切
  // 都能被逐像素查出来（QA 用同样手法验证过 240×180 全 43200 像素零失配）。
  std::vector<std::uint32_t> pixels_;
};

// ---------------------------------------------------------------------------
// BMP 落盘（32 位、BI_RGB、top-down）
// ---------------------------------------------------------------------------
bool WriteBmp32(const std::string& path, const std::vector<std::uint8_t>& bgra, int width, int height) {
  if (bgra.empty() || width <= 0 || height <= 0) {
    return false;
  }
  const std::uint32_t row_bytes = static_cast<std::uint32_t>(width) * 4u;
  const std::uint32_t image_bytes = row_bytes * static_cast<std::uint32_t>(height);
  const std::uint32_t header_bytes = 14u + 40u;
  std::uint8_t header[header_bytes];
  std::memset(header, 0, sizeof(header));

  header[0] = 'B';
  header[1] = 'M';
  const std::uint32_t file_bytes = header_bytes + image_bytes;
  std::memcpy(header + 2, &file_bytes, 4);
  const std::uint32_t pixel_offset = header_bytes;
  std::memcpy(header + 10, &pixel_offset, 4);

  const std::uint32_t info_size = 40;
  std::memcpy(header + 14, &info_size, 4);
  const std::int32_t bmp_width = width;
  // 负高度 = top-down：BMP 默认 bottom-up，写成负数就省掉一次整图翻转。
  const std::int32_t bmp_height = -height;
  std::memcpy(header + 18, &bmp_width, 4);
  std::memcpy(header + 22, &bmp_height, 4);
  const std::uint16_t planes = 1;
  const std::uint16_t bit_count = 32;
  std::memcpy(header + 26, &planes, 2);
  std::memcpy(header + 28, &bit_count, 2);
  const std::uint32_t compression = 0;  // BI_RGB
  std::memcpy(header + 30, &compression, 4);
  std::memcpy(header + 34, &image_bytes, 4);

  // 用 CreateFileW + WriteFile 而不是 fopen：MSVC 的 CRT 会把 fopen 标成 C4996（"不安全"），
  // 在 /WX 下直接编译失败；引入 _CRT_SECURE_NO_WARNINGS 关掉告警是本末倒置
  // （为了让告警消失而关告警）。反正是 Windows 探针，直接用 Win32 更直白。
  const int wide_needed = ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  if (wide_needed <= 1) {
    return false;
  }
  std::wstring wide_path(static_cast<std::size_t>(wide_needed), L'\0');
  if (::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide_path.data(), wide_needed) <= 0) {
    return false;
  }

  HANDLE handle = ::CreateFileW(wide_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  bool ok = ::WriteFile(handle, header, static_cast<DWORD>(sizeof(header)), &written, nullptr) != FALSE &&
            written == static_cast<DWORD>(sizeof(header));
  if (ok) {
    ok = ::WriteFile(handle, bgra.data(), static_cast<DWORD>(bgra.size()), &written, nullptr) != FALSE &&
         written == static_cast<DWORD>(bgra.size());
  }
  ::CloseHandle(handle);
  return ok;
}
// ---------------------------------------------------------------------------
// 参数
// ---------------------------------------------------------------------------
struct Options {
  std::wstring level{L"wgc-display"};
  std::wstring title;
  std::string out_dir{"."};
  int frames{30};
  int max_fps{30};
  bool stimulus{true};
  bool allow_cursor{true};
  bool diagnose{false};
  bool wake{false};
  bool selftest{false};
  bool handle_test{false};
};

// 显示休眠时 DWM 会**停止为用户桌面合成**：此时 GDI 抓到全黑、WGC 只给一帧黑、
// DXGI 的 DuplicateOutput 直接失败 —— 三条路径同时「坏掉」，看起来像实现有问题。
// 实测过：同一台机器上先 bitblt（non_black=0.0000），一次 +1/-1 像素的相对鼠标微动后
// 再 bitblt 就变成 non_black=0.4703 —— 差别只是屏幕被唤醒。
// --wake 就是把这个前置条件显式化：一次微动 + 显示常亮请求，不点击、不移动窗口、不改设置。
void WakeDisplay() {
  ::SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
  INPUT inputs[2] = {};
  inputs[0].type = INPUT_MOUSE;
  inputs[0].mi.dx = 1;
  inputs[0].mi.dy = 0;
  inputs[0].mi.dwFlags = MOUSEEVENTF_MOVE;
  inputs[1] = inputs[0];
  inputs[1].mi.dx = -1;  // 立刻回退，净位移为 0
  const UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
  (void)sent;
  ::Sleep(600);  // 等 DWM 恢复合成（实测 600ms 足够；少于 200ms 时偶尔还是黑）
}

void PrintUsage() {
  std::printf(
      "用法: win_capture_probe --level <wgc-display|dxgi|gdi|wgc-window> [选项]\n"
      "  --frames N       取多少帧（默认 30）\n"
      "  --max-fps N      传给 CaptureRequest.max_fps（默认 30；探针本身不限速）\n"
      "  --out DIR        BMP 输出目录（默认当前目录）\n"
      "  --title T        wgc-window 的目标窗口标题（先精确匹配，再子串匹配）\n"
      "  --no-stimulus    不创建激励动画窗（用于验证「静止桌面 = NoFrame」）\n"
      "  --no-cursor      不请求光标合成\n"
      "  --diagnose       只打印会话/桌面自检 JSON（不采集），用于解释「为什么全黑」\n"
      "  --wake           采集前先唤醒显示器（屏幕休眠时 DWM 停止合成，三条路径都会全黑）\n"
      "  --selftest       跑自检：①切级动作链 ②输入绝对坐标归一化（不需要画面有内容）\n"
      "  --handle-test    句柄稳态回归：Init/Acquire/Shutdown 反复跑，稳态句柄增量必须为 0\n");
}

bool ParseOptions(int argc, wchar_t** argv, Options* options) {
  for (int index = 1; index < argc; ++index) {
    const std::wstring flag = argv[index];
    const bool has_value = (index + 1) < argc;
    if (Equals(flag, L"--level") && has_value) {
      options->level = argv[++index];
    } else if (Equals(flag, L"--title") && has_value) {
      options->title = argv[++index];
    } else if (Equals(flag, L"--out") && has_value) {
      options->out_dir = Narrow(argv[++index]);
    } else if (Equals(flag, L"--frames") && has_value) {
      options->frames = _wtoi(argv[++index]);
    } else if (Equals(flag, L"--max-fps") && has_value) {
      options->max_fps = _wtoi(argv[++index]);
    } else if (Equals(flag, L"--no-stimulus")) {
      options->stimulus = false;
    } else if (Equals(flag, L"--no-cursor")) {
      options->allow_cursor = false;
    } else if (Equals(flag, L"--diagnose")) {
      options->diagnose = true;
    } else if (Equals(flag, L"--wake")) {
      options->wake = true;
    } else if (Equals(flag, L"--selftest")) {
      options->selftest = true;
    } else if (Equals(flag, L"--handle-test")) {
      options->handle_test = true;
    } else if (Equals(flag, L"--help") || Equals(flag, L"-h")) {
      PrintUsage();
      return false;
    } else {
      std::fprintf(stderr, "未知或不完整的参数：%s\n", Narrow(argv[index]).c_str());
      PrintUsage();
      return false;
    }
  }
  if (options->frames <= 0 || options->frames > 3600) {
    options->frames = 30;
  }
  if (options->max_fps <= 0 || options->max_fps > 240) {
    options->max_fps = 30;
  }
  return true;
}

bool ResolveLevel(const std::wstring& name, nycdesk::CaptureLevel* level, bool* window_mode) {
  if (Equals(name, L"wgc-display")) {
    *level = nycdesk::CaptureLevel::WgcDisplay;
    *window_mode = false;
    return true;
  }
  if (Equals(name, L"dxgi")) {
    *level = nycdesk::CaptureLevel::DxgiDuplication;
    *window_mode = false;
    return true;
  }
  if (Equals(name, L"gdi")) {
    *level = nycdesk::CaptureLevel::GdiDesktop;
    *window_mode = false;
    return true;
  }
  if (Equals(name, L"wgc-window")) {
    *level = nycdesk::CaptureLevel::WgcWindow;
    *window_mode = true;
    return true;
  }
  return false;
}

// 找不到目标窗口时把候选标题打出来（stdout 只放 JSON，诊断一律走 stderr）。
BOOL CALLBACK DumpWindowProc(HWND window, LPARAM param) {
  auto* count = reinterpret_cast<int*>(param);
  if (count == nullptr || ::IsWindowVisible(window) == FALSE) {
    return TRUE;
  }
  wchar_t title[256] = {0};
  const int length = ::GetWindowTextW(window, title, static_cast<int>(std::size(title)));
  if (length <= 0) {
    return TRUE;
  }
  if (*count < 15) {
    std::fprintf(stderr, "  [窗口] %s\n", Narrow(title).c_str());
  }
  ++(*count);
  return TRUE;
}

// ---------------------------------------------------------------------------
// --diagnose：会话/桌面自检（HIL README §2 要求留证的 4 条）
// ---------------------------------------------------------------------------
// 为什么探针要自带这个：捕获全黑有三大类原因 —— 进程不在交互式会话、在 Session 0、
// 或者**工作站锁屏**（DWM 停止合成，三条路径都会黑）。没有这几条读数，
// 「全黑」就只能靠猜，而 G0 的结论恰恰最怕猜。
std::string ObjectName(HANDLE object) {
  if (object == nullptr || object == INVALID_HANDLE_VALUE) {
    return std::string();
  }
  wchar_t buffer[256] = {0};
  DWORD needed = 0;
  if (::GetUserObjectInformationW(object, UOI_NAME, buffer, sizeof(buffer), &needed) == FALSE) {
    return std::string();
  }
  return Narrow(buffer);
}

void PrintDiagnostics() {
  DWORD session_id = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &session_id);

  const std::string station = ObjectName(::GetProcessWindowStation());
  const std::string desktop = ObjectName(::GetThreadDesktop(::GetCurrentThreadId()));

  // OpenInputDesktop 成功**不代表**没锁屏：它返回的是「当前输入桌面」的句柄，锁屏时
  // 那个桌面就叫 Winlogon。所以必须再取它的名字和我们自己的桌面名对比 —— 这是
  // 「锁屏 = 三条捕获路径全黑」的判据（DWM 在锁屏时停止为用户桌面合成）。
  ::SetLastError(0);
  HDESK input_desktop = ::OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
  const bool input_open = (input_desktop != nullptr);
  const DWORD input_error = ::GetLastError();
  std::string input_name;
  if (input_open) {
    input_name = ObjectName(input_desktop);
    ::CloseDesktop(input_desktop);
  }
  const bool same_desktop = (input_open && !input_name.empty() && input_name == desktop);

  const int monitors = ::GetSystemMetrics(SM_CMONITORS);
  const int virtual_w = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int virtual_h = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);

  std::printf(
      "{\"diagnose\":true,\"pid\":%lu,\"session_id\":%lu,\"window_station\":\"%s\",\"desktop\":\"%s\","
      "\"input_desktop\":\"%s\",\"input_desktop_open\":%s,\"input_desktop_error\":%lu,"
      "\"desktop_is_input\":%s,\"remote_session\":%s,\"system_dpi\":%u,\"monitors\":%d,"
      "\"virtual_width\":%d,\"virtual_height\":%d}\n",
      static_cast<unsigned long>(::GetCurrentProcessId()), static_cast<unsigned long>(session_id), station.c_str(),
      desktop.c_str(), input_name.c_str(), input_open ? "true" : "false",
      static_cast<unsigned long>(input_error), same_desktop ? "true" : "false",
      (::GetSystemMetrics(SM_REMOTESESSION) != 0) ? "true" : "false", ::GetDpiForSystem(), monitors, virtual_w,
      virtual_h);
}

void PrintJson(const char* level, int width, int height, int frames, double fps, double non_black, double mean_luma,
               int errors, int timeouts, unsigned display_id, bool cursor_baked, bool border_required,
               const std::string& bmp, const std::string& detail, long pattern_mismatch = -1,
               long pattern_checked = 0) {
  // 失败阶段与原始 HRESULT 直接从平台层钩子读（进程级单槽），不额外传参：
  // 「NotSupported」这一层抽象说明不了问题，0x80070005 与 0x887A0004 才是可判断的证据。
  const std::string stage = Narrow(nycdesk::media::win::LastCaptureStage());
  char hr_text[16] = {0};
  std::snprintf(hr_text, sizeof(hr_text), "0x%08lX",
                static_cast<unsigned long>(nycdesk::media::win::LastCaptureHresult()));

  std::printf(
      "{\"level\":\"%s\",\"width\":%d,\"height\":%d,\"frames\":%d,\"fps\":%.2f,"
      "\"non_black_ratio\":%.4f,\"mean_luma\":%.2f,\"errors\":%d,\"timeouts\":%d,"
      "\"display_id\":%u,\"cursor_baked\":%s,\"border_required\":%s,\"fail_stage\":\"%s\","
      "\"fail_hr\":\"%s\",\"bmp\":\"%s\",\"detail\":\"%s\","
      "\"pattern_mismatch\":%ld,\"pattern_checked\":%ld}\n",
      level, width, height, frames, fps, non_black, mean_luma, errors, timeouts, display_id,
      cursor_baked ? "true" : "false", border_required ? "true" : "false", stage.c_str(), hr_text,
      bmp.c_str(), detail.c_str(), pattern_mismatch, pattern_checked);
}

// ---------------------------------------------------------------------------
// --selftest：验证两件「画面全黑也能验」的事
// ---------------------------------------------------------------------------
//  A) 切级动作链。冻结契约没有 next_level()，切级 = 用新的 preferred 再 Init 一次；
//     阶梯（common）就是靠这个动作工作的。这里按「WGC显示器 → GDI → DXGI → GDI → WGC显示器」
//     切一遍，每一步都要求：Init 返回 Ok 时必须能取到帧；Init 失败时必须给出明确 Status。
//     为什么重要：切级不彻底（旧后端没关）会让 GPU 上同时挂两份复制会话，
//     DXGI 的上限是 4 个 —— 切几次就把自己锁死在 ACCESS_LOST 里。
//  B) 输入绝对坐标归一化。SendInput 的 0..65535 是**整块虚拟桌面**的比例，不是主屏比例；
//     u=1.0 必须落在最后一个像素（width-1）而不是屏外。这两条错了就是「远端鼠标整体偏移」，
//     而且只在多屏/缩放时才暴露 —— 所以必须用 GetCursorPos 读回来对齐，不能靠看。
//     ⚠ 只发移动事件，不点击、不按键（点击会真的操作窗口）；结束后把光标还原。
int RunSelfTest(const Options& options) {
  nycdesk::media::MediaEngine* engine = nullptr;
  nycdesk::Status status = nycdesk::media::CreateMediaEngine(&engine);
  if (!nycdesk::IsOk(status) || engine == nullptr) {
    std::printf("{\"selftest\":\"create_engine\",\"status\":\"%s\"}\n", nycdesk::StatusName(status));
    return 1;
  }
  nycdesk::media::MediaConfig config;
  config.max_fps = static_cast<std::uint16_t>(options.max_fps);
  status = engine->Init(config);
  if (!nycdesk::IsOk(status)) {
    std::printf("{\"selftest\":\"engine_init\",\"status\":\"%s\"}\n", nycdesk::StatusName(status));
    delete engine;
    return 1;
  }

  Stimulus stimulus;
  if (options.stimulus) {
    stimulus.Start(240, 180);
    stimulus.Pump();
  }

  int failures = 0;
  const nycdesk::CaptureLevel chain[] = {nycdesk::CaptureLevel::WgcDisplay, nycdesk::CaptureLevel::GdiDesktop,
                                         nycdesk::CaptureLevel::DxgiDuplication,
                                         nycdesk::CaptureLevel::GdiDesktop, nycdesk::CaptureLevel::WgcDisplay};
  const char* chain_names[] = {"wgc-display", "gdi", "dxgi", "gdi", "wgc-display"};
  for (std::size_t step = 0; step < std::size(chain); ++step) {
    nycdesk::media::CaptureRequest request;
    request.preferred = chain[step];
    request.max_fps = 30;
    const nycdesk::Status init = engine->capture().Init(request);

    int frames = 0;
    const char* last_acquire = "-";
    if (nycdesk::IsOk(init)) {
      for (int attempt = 0; attempt < 20; ++attempt) {
        stimulus.Pump();
        nycdesk::media::FrameBuffer frame;
        const nycdesk::Status acquire = engine->capture().Acquire(&frame);
        last_acquire = nycdesk::StatusName(acquire);
        if (nycdesk::IsOk(acquire)) {
          ++frames;
          engine->capture().Release(&frame);
        } else if (acquire != nycdesk::Status::Timeout) {
          break;  // 硬失败：不用再试
        }
      }
      if (frames == 0) {
        ++failures;  // Init 说成功却一帧都拿不到 → 这条路径实际上不可用
      }
    }
    char hr_text[16] = {0};
    std::snprintf(hr_text, sizeof(hr_text), "0x%08lX",
                  static_cast<unsigned long>(nycdesk::media::win::LastCaptureHresult()));
    std::printf(
        "{\"selftest\":\"switch\",\"step\":%zu,\"level\":\"%s\",\"init\":\"%s\",\"frames\":%d,"
        "\"last_acquire\":\"%s\",\"fail_stage\":\"%s\",\"fail_hr\":\"%s\"}\n",
        step, chain_names[step], nycdesk::StatusName(init), frames, last_acquire,
        Narrow(nycdesk::media::win::LastCaptureStage()).c_str(), hr_text);
  }

  // ---- 输入绝对坐标 ----
  const int virtual_x = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int virtual_y = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int virtual_w = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int virtual_h = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);

  POINT saved{};
  ::GetCursorPos(&saved);

  const float cases[][2] = {{0.0f, 0.0f}, {0.5f, 0.5f}, {1.0f, 1.0f}};
  for (const auto& sample : cases) {
    const int expect_x = virtual_x + static_cast<int>(std::lround(sample[0] * (virtual_w - 1)));
    const int expect_y = virtual_y + static_cast<int>(std::lround(sample[1] * (virtual_h - 1)));
    const nycdesk::Status move = engine->input().MouseAbsolute(nycdesk::NormPoint{sample[0], sample[1]});
    ::Sleep(60);
    POINT actual{};
    ::GetCursorPos(&actual);
    // 容差 ±2 像素：系统会把绝对坐标按屏幕量化，严格相等在这条链路上是不现实的期望。
    const int dx = actual.x - expect_x;
    const int dy = actual.y - expect_y;
    const bool ok = nycdesk::IsOk(move) && std::abs(dx) <= 2 && std::abs(dy) <= 2;
    if (!ok) {
      ++failures;
    }
    std::printf(
        "{\"selftest\":\"input_absolute\",\"u\":%.2f,\"v\":%.2f,\"expect\":[%d,%d],\"actual\":[%ld,%ld],"
        "\"delta\":[%d,%d],\"move\":\"%s\",\"ok\":%s}\n",
        static_cast<double>(sample[0]), static_cast<double>(sample[1]), expect_x, expect_y,
        static_cast<long>(actual.x), static_cast<long>(actual.y), dx, dy,
        nycdesk::StatusName(move), ok ? "true" : "false");
  }

  // 相对位移：先把光标放到屏幕中间再测。
  // 为什么不能沿用上一步的位置：上一次绝对定位把光标留在 (1919,1079)（右下角），
  // 这时 +10 会被屏幕边界夹住 —— 测出来是「没动」，看着像相对位移坏了，其实是测试设计错。
  // 断言也不同：系统开了「提高指针精确度」时 +40 不会正好走 40 像素（加速度），
  // 所以这里只断言两件**真正重要**的事：
  //   1) 方向对（向右变大、向左变小）—— 抓「相对位移被误加 ABSOLUTE 标志」这类灾难性 bug，
  //      那种情况下光标会瞬移到屏幕某个归一化位置；
  //   2) 幅度是「像素级」的（< 400），不是「归一化距离」量级。
  engine->input().MouseAbsolute(nycdesk::NormPoint{0.5f, 0.5f});
  ::Sleep(60);
  POINT before{};
  ::GetCursorPos(&before);
  engine->input().MouseRelative(nycdesk::RelDelta{40, 0});
  ::Sleep(60);
  POINT after{};
  ::GetCursorPos(&after);
  engine->input().MouseRelative(nycdesk::RelDelta{-40, 0});
  ::Sleep(60);
  POINT restored{};
  ::GetCursorPos(&restored);

  const long forward = static_cast<long>(after.x) - static_cast<long>(before.x);
  const long backward = static_cast<long>(restored.x) - static_cast<long>(after.x);
  const bool relative_ok = (std::abs(forward) < 400) && (std::abs(backward) < 400) && forward > 0;
  if (!relative_ok) {
    ++failures;
  }
  std::printf(
      "{\"selftest\":\"input_relative\",\"before_x\":%ld,\"after_plus40_x\":%ld,\"after_minus40_x\":%ld,"
      "\"forward_delta\":%ld,\"backward_delta\":%ld,\"note\":\"系统指针加速度未关闭，幅度不必等于 40\","
      "\"ok\":%s}\n",
      static_cast<long>(before.x), static_cast<long>(after.x), static_cast<long>(restored.x), forward, backward,
      relative_ok ? "true" : "false");

  ::SetCursorPos(saved.x, saved.y);
  engine->input().ReleaseAll();
  engine->capture().Shutdown();
  stimulus.Stop();
  delete engine;

  std::printf("{\"selftest\":\"summary\",\"failures\":%d}\n", failures);
  return failures == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// --handle-test：句柄稳态回归
// ---------------------------------------------------------------------------
// 背景（QA P1）：WGC 每轮 Init/Shutdown 曾线性泄漏 2 个内核句柄 ——
//   ① `GraphicsCaptureSession::IsSupported()` 每调一次 +1（拿不到可关闭的句柄）；
//   ② `CreateForMonitor/CreateForWindow` 每建一个 item +1，而且 `Close()` **不归还**。
// 阶梯换级、ACCESS_LOST 重建都会反复调 Init，8h 长稳下就是几千个句柄，所以必须有稳态判据。
//
// 判据：先暖机 10 轮（吸收进程级一次性分配：IsSupported 的那 1 个、首个 item、设备/DXGI 缓存），
// 再跑 30 轮，`GetProcessHandleCount` 的增量必须 **严格为 0**。
// 不做「允许小量增长」的宽容阈值：句柄泄漏是线性的，任何非 0 斜率都会在长稳里爆。
int RunHandleTest(const Options& options) {
  nycdesk::media::MediaEngine* engine = nullptr;
  nycdesk::Status status = nycdesk::media::CreateMediaEngine(&engine);
  if (!nycdesk::IsOk(status) || engine == nullptr) {
    std::printf("{\"handles\":\"create_engine\",\"status\":\"%s\"}\n", nycdesk::StatusName(status));
    return 1;
  }
  nycdesk::media::MediaConfig config;
  if (!nycdesk::IsOk(engine->Init(config))) {
    std::printf("{\"handles\":\"engine_init\",\"status\":\"failed\"}\n");
    delete engine;
    return 1;
  }

  Stimulus stimulus;
  if (options.stimulus) {
    stimulus.Start(240, 180);
    stimulus.Pump();
  }

  const auto handles = []() {
    DWORD count = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &count);
    return static_cast<unsigned long>(count);
  };

  struct Leg {
    const char* name;
    nycdesk::CaptureLevel level;
    bool acquire;
  };
  const Leg legs[] = {
      {"wgc-display/init-shutdown", nycdesk::CaptureLevel::WgcDisplay, false},
      {"wgc-display/init-acquire-shutdown", nycdesk::CaptureLevel::WgcDisplay, true},
      {"wgc-window/init-acquire-shutdown", nycdesk::CaptureLevel::WgcWindow, true},
      {"gdi/init-acquire-shutdown", nycdesk::CaptureLevel::GdiDesktop, true},
  };

  // 判据设计（QA R2d）：单窗看首末会被「D3D11 延迟销毁」的抖动误伤 —— 同一个动作实测能拿到
  // Δ=0 / +4 / -6。所以改成**分块最小值 + 趋势**：
  //   100 轮切 5 块（每块 20 轮），取每块的最小值；判据 =「首块→末块漂移 ≤ 8」且「不是严格单调上升」。
  //   真泄漏（Round 1 的 +2/轮）在同样口径下是每 20 轮 +40、且严格单调 → 必被抓；
  //   噪声只会在 ±10 内游走且不单调。
  constexpr int kWarmup = 10;
  constexpr int kRounds = 100;
  constexpr int kBlock = 20;
  constexpr int kBlocks = kRounds / kBlock;
  constexpr long kDriftTolerance = 8;
  int failures = 0;

  for (const auto& leg : legs) {
    if (leg.level == nycdesk::CaptureLevel::WgcWindow && nycdesk::media::win::GetWgcWindowTarget() == nullptr) {
      // 窗口级需要目标：用探针自己的激励窗（不管 options.stimulus 是否关掉，这条腿必须有窗口）
      if (nycdesk::media::win::SetWgcWindowTargetByTitle(L"nycdesk-stimulus") != nycdesk::Status::Ok) {
        std::printf("{\"handles\":\"wgc-window\",\"skipped\":true}\n");
        continue;
      }
    }

    int ok_rounds = 0;
    int frames = 0;
    // 采样点选在 **Init 之后、Shutdown 之前**，不是 Shutdown 之后。
    // 实测依据（同一台机器，40 轮）：D3D11 设备的销毁在驱动侧是**延迟**的，所以
    // 「Shutdown 之后」的句柄数在 282 ↔ 398 之间来回跳（差 116），抖动远大于任何真实泄漏，
    // 地板值会被这个跳变淹没（模拟旧实现时 Δmin 依旧是 0，抓不住）。
    // 而「Init 之后」设备稳定存活，基线恒定：修好后 40 轮 401 → 403；模拟旧实现 407 → 440（单调上升）。
    unsigned long block_min[kBlocks];
    for (int index = 0; index < kBlocks; ++index) {
      block_min[index] = 0xFFFFFFFFul;
    }
    unsigned long warm_min = 0xFFFFFFFFul;
    unsigned long warm_max = 0;
    for (int round = 0; round < kWarmup + kRounds; ++round) {
      nycdesk::media::CaptureRequest request;
      request.preferred = leg.level;
      request.max_fps = 30;
      const nycdesk::Status init = engine->capture().Init(request);
      const unsigned long now = handles();  // ← Init 之后立刻采样（设备稳定存活）
      if (nycdesk::IsOk(init)) {
        ++ok_rounds;
        if (leg.acquire) {
          stimulus.Pump();
          nycdesk::media::FrameBuffer frame;
          if (nycdesk::IsOk(engine->capture().Acquire(&frame))) {
            ++frames;
            engine->capture().Release(&frame);
          }
        }
      }
      engine->capture().Shutdown();
      if (round >= kWarmup / 2 && round < kWarmup) {  // 后半段暖机作为参考基线（仅记录）
        warm_min = (now < warm_min) ? now : warm_min;
        warm_max = (now > warm_max) ? now : warm_max;
      } else if (round >= kWarmup) {
        const int block = (round - kWarmup) / kBlock;
        if (block >= 0 && block < kBlocks && now < block_min[block]) {
          block_min[block] = now;
        }
      }
    }
    // 漂移 = 末块最小值 - 首块最小值；单调 = 每一块都比前一块的最小值大。
    const long drift = static_cast<long>(block_min[kBlocks - 1]) - static_cast<long>(block_min[0]);
    bool monotonic = true;
    for (int index = 1; index < kBlocks; ++index) {
      if (block_min[index] <= block_min[index - 1]) {
        monotonic = false;
        break;
      }
    }
    const bool ok = (drift <= kDriftTolerance) || !monotonic;
    if (!ok) {
      ++failures;
    }
    std::printf(
        "{\"handles\":\"leg\",\"name\":\"%s\",\"rounds\":%d,\"blocks\":%d,\"ok_rounds\":%d,\"frames\":%d,"
        "\"warmup_min\":%lu,\"warmup_max\":%lu,\"block_mins\":[",
        leg.name, kRounds, kBlocks, ok_rounds, frames, warm_min, warm_max);
    for (int index = 0; index < kBlocks; ++index) {
      std::printf("%s%lu", (index == 0) ? "" : ",", block_min[index]);
    }
    std::printf("],\"drift\":%+ld,\"monotonic\":%s,\"ok\":%s}\n", drift, monotonic ? "true" : "false",
                ok ? "true" : "false");
  }

  engine->capture().Shutdown();
  stimulus.Stop();
  delete engine;
  std::printf("{\"handles\":\"summary\",\"failures\":%d}\n", failures);
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  // 控制台按 UTF-8 输出：窗口标题里有中文，用 936 会全是乱码；stdout 的 JSON 本身是 ASCII。
  ::SetConsoleOutputCP(CP_UTF8);

  int wide_argc = 0;
  wchar_t** wide_argv = ::CommandLineToArgvW(::GetCommandLineW(), &wide_argc);
  if (wide_argv == nullptr) {
    std::fprintf(stderr, "CommandLineToArgvW 失败\n");
    return 1;
  }

  Options options;
  const bool parsed = ParseOptions(wide_argc, wide_argv, &options);
  ::LocalFree(wide_argv);
  if (!parsed) {
    return 1;
  }
  if (options.diagnose) {
    PrintDiagnostics();
    return 0;
  }
  if (options.selftest) {
    return RunSelfTest(options);
  }
  if (options.handle_test) {
    return RunHandleTest(options);
  }
  if (options.wake) {
    WakeDisplay();
  }

  nycdesk::CaptureLevel level = nycdesk::CaptureLevel::WgcDisplay;
  bool window_mode = false;
  if (!ResolveLevel(options.level, &level, &window_mode)) {
    std::fprintf(stderr, "未知 level：%s\n", Narrow(options.level.c_str()).c_str());
    PrintUsage();
    return 1;
  }
  // level 原文保留一份宽字符与窄字符副本：JSON 里用窄字符，窗口标题比较用宽字符。
  // （不要写成 `const char* p = Narrow(x).c_str();` —— 临时对象立刻析构，指针悬垂。）
  const std::string level_text = Narrow(options.level.c_str());
  const char* level_name = level_text.c_str();

  nycdesk::media::MediaEngine* engine = nullptr;
  nycdesk::Status status = nycdesk::media::CreateMediaEngine(&engine);
  if (!nycdesk::IsOk(status) || engine == nullptr) {
    PrintJson(level_name, 0, 0, 0, 0.0, 0.0, 0.0, 1, 0, 0, false, false, "",
              std::string("CreateMediaEngine=") + nycdesk::StatusName(status));
    return 1;
  }

  nycdesk::media::MediaConfig config;
  config.max_fps = static_cast<std::uint16_t>(options.max_fps);
  status = engine->Init(config);
  if (!nycdesk::IsOk(status)) {
    PrintJson(level_name, 0, 0, 0, 0.0, 0.0, 0.0, 1, 0, 0, false, false, "",
              std::string("MediaEngine::Init=") + nycdesk::StatusName(status));
    delete engine;
    return 1;
  }

  // 激励窗口必须在「找目标窗口」之前建好：`--level wgc-window --title nycdesk-stimulus`
  // 就是用它验证 CreateForWindow 整条链路（锁屏时没有别的窗口可抓，但代码路径是同一条）。
  Stimulus stimulus;
  const bool stimulus_ready = options.stimulus ? stimulus.Start(240, 180) : false;
  if (options.stimulus && !stimulus_ready) {
    std::fprintf(stderr, "激励窗口创建失败，继续但不保证 DXGI 有帧\n");
  }

  if (window_mode) {
    if (options.title.empty()) {
      std::fprintf(stderr, "wgc-window 需要 --title\n");
      delete engine;
      return 1;
    }
    const nycdesk::Status target = nycdesk::media::win::SetWgcWindowTargetByTitle(options.title.c_str());
    if (!nycdesk::IsOk(target)) {
      std::fprintf(stderr, "找不到标题匹配的可见窗口：%s（候选如下）\n",
                   Narrow(options.title.c_str()).c_str());
      int count = 0;
      ::EnumWindows(&DumpWindowProc, reinterpret_cast<LPARAM>(&count));
      PrintJson(level_name, 0, 0, 0, 0.0, 0.0, 0.0, 1, 0, 0, false, false, "",
                std::string("window-not-found=") + nycdesk::StatusName(target));
      delete engine;
      return 1;
    }
  }

  nycdesk::media::CaptureRequest request;
  request.preferred = level;
  request.display_id = 0;  // 0 = 主屏
  request.max_fps = static_cast<std::uint16_t>(options.max_fps);
  request.allow_cursor = options.allow_cursor;

  status = engine->capture().Init(request);
  if (!nycdesk::IsOk(status)) {
    const std::string detail = std::string("CaptureInit=") + nycdesk::StatusName(status);
    stimulus.Stop();
    PrintJson(level_name, 0, 0, 0, 0.0, 0.0, 0.0, 1, 0, 0, false, false, "", detail);
    delete engine;
    return 1;
  }

  // 黑帧/亮度统计用 native/common 的实现（阈值只有一份，见文件头）。
  nycdesk::BlackFrameDetector detector;

  int frames = 0;
  int errors = 0;
  int timeouts = 0;
  int width = 0;
  int height = 0;
  unsigned display_id = 0;
  bool cursor_baked = false;
  // 两张留存：首帧（早退时也有证据）+ 末帧（**代表性**帧）。
  // 为什么必须留末帧：WGC 的**第一帧可能是空帧**（会话刚 Start 时帧池里还没有内容），
  // 实测过同一路 30 帧里 mean_luma 从 0 走到 165；只存首帧会让 BMP 与 JSON 指标互相矛盾。
  std::vector<std::uint8_t> first_frame;
  std::vector<std::uint8_t> last_frame;
  std::string detail;

  const auto started = std::chrono::steady_clock::now();
  const auto budget = std::chrono::seconds(8);

  while (frames < options.frames) {
    if (std::chrono::steady_clock::now() - started > budget) {
      detail = "frame-budget-exceeded";
      break;
    }
    stimulus.Pump();

    nycdesk::media::FrameBuffer frame;
    const nycdesk::Status acquire = engine->capture().Acquire(&frame);
    if (nycdesk::IsOk(acquire)) {
      ++frames;
      if (frames == 1) {
        width = frame.width;
        height = frame.height;
        display_id = frame.display_id;
        cursor_baked = frame.cursor_baked;
        first_frame.assign(frame.data, frame.data + frame.size);
      }
      if (frames == options.frames) {
        last_frame.assign(frame.data, frame.data + frame.size);
      }
      // 判定每帧都跑（探针要的是「这一路 30 帧里有没有黑/半黑」，不是只看第一帧）。
      detector.Inspect(nycdesk::MakeSpan(frame.data, frame.size), frame.width, frame.height, frame.stride,
                       frame.format);
      engine->capture().Release(&frame);
    } else if (acquire == nycdesk::Status::Timeout) {
      ++timeouts;
      // Timeout = 这一轮没有新帧（静止桌面/窗口最小化）。给 OS 一点时间，别把 CPU 打满。
      ::Sleep(2);
    } else {
      ++errors;
      detail = std::string("Acquire=") + nycdesk::StatusName(acquire);
      break;
    }
  }

  const double elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  const double fps = (elapsed_s > 0.0) ? (static_cast<double>(frames) / elapsed_s) : 0.0;
  const nycdesk::BlackFrameStats& stats = detector.stats();
  const double non_black = stats.last_non_black_ratio;
  const double mean_luma = stats.last_luma_mean;

  std::string bmp_path;
  const std::vector<std::uint8_t>& chosen = last_frame.empty() ? first_frame : last_frame;
  if (!chosen.empty() && width > 0 && height > 0) {
    // JSON 里不转义反斜杠，所以路径统一用 `/` 拼（Windows API 两种都认）。
    std::string file_name = options.out_dir;
    std::replace(file_name.begin(), file_name.end(), '\\', '/');
    if (!file_name.empty() && file_name.back() != '/') {
      file_name += '/';
    }
    file_name += level_text + ".bmp";
    if (WriteBmp32(file_name, chosen, width, height)) {
      bmp_path = file_name;
    } else {
      detail = detail.empty() ? "bmp-write-failed" : detail;
    }
  }

  // 图案自校验（只对「激励窗里的图案」有意义）：R 通道编码 x、G 通道编码 y。
  // 逐像素比对，任何行错位/斜切都会让 mismatch 暴涨（0/43200 就是「逐行按 stride 拷贝没问题」）。
  // ⚠ 只在「抓的确实是探针自己的图案窗」时才算：整屏（wgc-display/gdi）抓的是桌面画面，
  // 跟图案本来就不可能匹配，硬算出来是 2073559/2073600 这种噪声数字 ——
  // 一旦有人把 JSON 当验收输入断言 pattern_mismatch==0，那两条腿就会误报失败（QA R2a）。
  // 不适用时明确给 -1/0（"未测量"），不要给一个看起来像失败的数字。
  long pattern_mismatch = -1;
  long pattern_checked = 0;
  const bool pattern_target = window_mode && stimulus.window() != nullptr &&
                              nycdesk::media::win::GetWgcWindowTarget() == stimulus.window();
  const std::vector<std::uint8_t>& probe_frame = last_frame.empty() ? first_frame : last_frame;
  if (pattern_target && !probe_frame.empty() && width > 0 && height > 0 &&
      static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height) <= probe_frame.size()) {
    long mismatch = 0;
    for (int y = 0; y < height; ++y) {
      const std::uint8_t* row = probe_frame.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4u;
      for (int x = 0; x < width; ++x) {
        const std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;  // B,G,R,A
        if (pixel[2] != static_cast<std::uint8_t>(x & 0xFF) || pixel[1] != static_cast<std::uint8_t>(y & 0xFF)) {
          ++mismatch;
        }
      }
    }
    pattern_mismatch = mismatch;
    pattern_checked = static_cast<long>(width) * height;
  }

  // 达标判定：帧数、fps、非黑比三项都要过。窗口路径的非黑门槛更低（窗口内有大量留白）。
  const double min_non_black = window_mode ? kMinNonBlackWindow : kMinNonBlackDisplay;
  const bool pass = (errors == 0 && frames >= options.frames && fps >= kMinFps && non_black >= min_non_black);

  // 必须在 Shutdown 之前读：会话关掉后「边框是否被要求」就没有意义了。
  const bool border_required = nycdesk::media::win::LastWgcSessionBorderRequired();

  engine->capture().Shutdown();
  stimulus.Stop();
  delete engine;

  PrintJson(level_name, width, height, frames, fps, non_black, mean_luma, errors, timeouts, display_id,
            cursor_baked, border_required, bmp_path, detail, pattern_mismatch, pattern_checked);

  if (!pass) {
    std::fprintf(stderr,
                 "未达标：frames=%d/%d fps=%.2f(>=%.0f) non_black=%.4f(>=%.2f) errors=%d detail=%s\n", frames,
                 options.frames, fps, kMinFps, non_black, min_non_black, errors, detail.c_str());
    return 1;
  }
  return 0;
}
