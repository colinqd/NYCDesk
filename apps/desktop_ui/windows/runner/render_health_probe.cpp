#include "render_health_probe.h"

#include <dwmapi.h>

namespace nycdesk {
namespace platform {
namespace {

// 32bpp 自顶向下的 DIB：SampleRegionFromBgra 按行指针读，方向不影响统计，
// 但自顶向下能让「客户区偏移」这种坐标算术保持在屏幕坐标系里，少一次翻转思考。
struct DibSection {
  HBITMAP bitmap = nullptr;
  void* bits = nullptr;
  int row_bytes = 0;
};

bool CreateDib(HDC reference, int width, int height, DibSection* out) {
  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;  // 负 = 自顶向下
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  out->bitmap = ::CreateDIBSection(reference, &info, DIB_RGB_COLORS, &out->bits, nullptr, 0);
  out->row_bytes = width * 4;
  return out->bitmap != nullptr && out->bits != nullptr;
}

}  // namespace

WindowHealthSample SampleWindowHealth(HWND window, HealthCaptureLeg leg) {
  WindowHealthSample result;
  if (window == nullptr || !::IsWindow(window)) {
    result.error = ERROR_INVALID_WINDOW_HANDLE;
    return result;
  }

  RECT client = {};
  if (!::GetClientRect(window, &client)) {
    result.error = ::GetLastError();
    return result;
  }
  const int client_width = client.right - client.left;
  const int client_height = client.bottom - client.top;
  if (client_width <= 0 || client_height <= 0) {
    result.error = ERROR_INVALID_PARAMETER;  // 最小化/未布局：客户区 0×0，不是「空白」
    return result;
  }

  POINT client_origin = {0, 0};
  if (!::ClientToScreen(window, &client_origin)) {
    result.error = ::GetLastError();
    return result;
  }

  // DIB 尺寸与采样起点按腿分开：
  //   屏幕腿：DIB 就是客户区，直接从屏幕客户区原点拷。
  //   PrintWindow 腿：它按**窗口**坐标绘制（含标题栏），所以 DIB 按窗口大小开，
  //   再把采样指针挪到客户区在窗口里的位置。这样两条腿统计的是同一块矩形。
  int dib_width = client_width;
  int dib_height = client_height;
  int offset_x = 0;
  int offset_y = 0;
  if (leg == HealthCaptureLeg::kPrintWindow) {
    RECT window_rect = {};
    if (!::GetWindowRect(window, &window_rect)) {
      result.error = ::GetLastError();
      return result;
    }
    dib_width = window_rect.right - window_rect.left;
    dib_height = window_rect.bottom - window_rect.top;
    offset_x = client_origin.x - window_rect.left;
    offset_y = client_origin.y - window_rect.top;
    if (dib_width <= 0 || dib_height <= 0 || offset_x < 0 || offset_y < 0 ||
        offset_x + client_width > dib_width || offset_y + client_height > dib_height) {
      result.error = ERROR_INVALID_PARAMETER;
      return result;
    }
  }

  // 先确认客户区中心就是我们自己的窗口：被别的置顶/前台窗口压住时，屏幕腿抓到的是别人的
  // 像素，判成 Blank 会把好界面换成 GDI 面板（实测踩过：抓回来的是用户正在用的 IDE）。
  POINT center = {client_origin.x + client_width / 2, client_origin.y + client_height / 2};
  if (leg == HealthCaptureLeg::kScreen) {
    const HWND at_center = ::WindowFromPoint(center);
    const HWND our_root = ::GetAncestor(window, GA_ROOT);
    const bool ours = at_center != nullptr &&
                      (at_center == window || ::IsChild(window, at_center) ||
                       ::GetAncestor(at_center, GA_ROOT) == our_root);
    if (!ours) {
      result.exposed = false;
      result.error = ERROR_RETRY;
      return result;
    }
  }

  HDC screen = ::GetDC(nullptr);
  if (screen == nullptr) {
    result.error = ::GetLastError();
    return result;
  }
  HDC memory = ::CreateCompatibleDC(screen);
  DibSection dib;
  if (memory == nullptr || !CreateDib(screen, dib_width, dib_height, &dib)) {
    result.error = ::GetLastError();
    if (memory != nullptr) {
      ::DeleteDC(memory);
    }
    ::ReleaseDC(nullptr, screen);
    return result;
  }

  HGDIOBJ previous = ::SelectObject(memory, dib.bitmap);
  bool drew = false;
  if (leg == HealthCaptureLeg::kScreen) {
    // CAPTUREBLT 把分层窗口也包含进来：Flutter 若走了分层/合成表面，不带这一位会漏。
    drew = ::BitBlt(memory, 0, 0, client_width, client_height, screen, client_origin.x, client_origin.y,
                    SRCCOPY | CAPTUREBLT) != FALSE;
  } else {
    drew = ::PrintWindow(window, memory, 2 /* PW_RENDERFULLCONTENT */) != FALSE;
  }
  const DWORD draw_error = drew ? 0 : ::GetLastError();

  // 统计必须在撤掉 DIB 之前做完：DeleteObject(dib.bitmap) 会把 dib.bits 指向的像素一起
  // 释放掉，之后再按指针读就是 use-after-free（第一版就是这么崩的：进程在首帧自证时静默退出）。
  if (drew) {
    const auto* base = static_cast<const unsigned char*>(dib.bits) +
                       static_cast<std::size_t>(offset_y) * static_cast<std::size_t>(dib.row_bytes) +
                       static_cast<std::size_t>(offset_x) * 4;
    result.width = client_width;
    result.height = client_height;
    result.sample = SampleRegionFromBgra(base, client_width, client_height, dib.row_bytes, 0);
    result.captured = result.sample.measured;
    if (!result.captured) {
      result.error = ERROR_INVALID_DATA;
    }
  }

  ::SelectObject(memory, previous);
  ::DeleteDC(memory);
  ::DeleteObject(dib.bitmap);
  ::ReleaseDC(nullptr, screen);

  if (!drew) {
    result.error = draw_error;
  }
  return result;
}

WindowRaiseGuard::WindowRaiseGuard(HWND window) : window_(window) {
  if (window_ == nullptr || !::IsWindow(window_) || !::IsWindowVisible(window_)) {
    return;
  }
  const LONG_PTR ex_style = ::GetWindowLongPtr(window_, GWL_EXSTYLE);
  if ((ex_style & WS_EX_TOPMOST) != 0) {
    return;  // 已经在最前：不动 Z 序
  }
  // SWP_NOACTIVATE：抢焦点会把用户正在输入的东西打断，这里只需要「在最上层被合成」。
  if (::SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE) {
    raised_ = true;
    ::DwmFlush();
  }
}

WindowRaiseGuard::~WindowRaiseGuard() {
  if (!raised_ || window_ == nullptr || !::IsWindow(window_)) {
    return;
  }
  ::SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

}  // namespace platform
}  // namespace nycdesk
