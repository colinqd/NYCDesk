#pragma once

// 探针共用的「自己会变色的动画激励窗」（header-only，只给 tests/hil/gcad0/probe 用）。
//
// 为什么抽出来：捕获探针（win_capture_probe）与四段管线探针（frame_pipeline_probe）都要一个
// 「屏幕真的在动」的来源。窗口过程里有四处一漏就出事的细节：
//   * WS_EX_NOACTIVATE + TOOLWINDOW：不进 Alt+Tab、**不抢焦点** —— 本仓库明令测试不得干扰
//     用户正在用的桌面，抢焦点会让随后的按键落进我们的窗口；
//   * this 指针走 GWLP_USERDATA：静态窗口过程没有别的办法拿到实例；
//   * 定时器消息只进创建线程的队列：调用方必须 Pump()，否则窗体会定格；
//   * 32bpp BI_RGB + 负 biHeight：与 DIB/FrameBuffer 的行主序一致。
// 复制一份到新探针里，任何一份漏掉第一条都会在用户桌面上抢焦点，而这在只看日志的验收里
// 完全看不出来。
//
// 图案必须是图案而不是纯色：R 通道编码 x、G 通道编码 y、B 通道每帧变化。纯色图只能证明
// 「padding 没混进画面」，证明不了「逐行按 stride 拷贝」—— 行错位时纯色图仍是同一个颜色。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {
namespace hil_probe {

class StimulusWindow {
 public:
  // 放在主屏右下角：够大能改变大片像素，够小不挡住被观察的窗口。
  bool Start(int width, int height) {
    const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
    const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
    const int x = (screen_w > width + 40) ? (screen_w - width - 20) : 20;
    const int y = (screen_h > height + 40) ? (screen_h - height - 60) : 20;
    return StartAt(width, height, x, y);
  }

  // 指定位置：「整屏都在动」这类负载要把窗口铺满显示器，默认的右下角小窗做不到。
  bool StartAt(int width, int height, int x, int y) {
    const HINSTANCE instance = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = &StimulusWindow::WindowProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = L"NYCDeskCaptureProbeStimulus";
    window_class.hbrBackground = nullptr;  // 自己在 WM_PAINT 里填，避免闪白
    if (::RegisterClassExW(&window_class) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      return false;
    }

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
    auto* self = reinterpret_cast<StimulusWindow*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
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
        //   R = x、G = y、B = 每帧变化的亮度（压在 [64,191]，保证 luma > 16）。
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
  std::vector<std::uint32_t> pixels_;
};

}  // namespace hil_probe
}  // namespace nycdesk
