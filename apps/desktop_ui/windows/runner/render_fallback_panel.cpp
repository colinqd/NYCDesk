#include "render_fallback_panel.h"

#include "runner_log.h"

namespace {

// 与 display_topology_probe 的提示条同一套配色规矩：深底亮字，和普通窗口明显不同 ——
// 这条不是「通知」，是「你的窗口整块没有内容」。
constexpr COLORREF kPanelBackground = RGB(24, 24, 27);
constexpr COLORREF kPanelText = RGB(235, 235, 240);
constexpr UINT_PTR kRetryButtonId = 0x4E52;

int SystemDpi() {
  if (HDC screen = ::GetDC(nullptr)) {
    const int dpi = ::GetDeviceCaps(screen, LOGPIXELSY);
    ::ReleaseDC(nullptr, screen);
    if (dpi > 0) {
      return dpi;
    }
  }
  return 96;
}


}  // namespace

RenderFallbackPanel::~RenderFallbackPanel() {
  DestroyChildren();
}

void RenderFallbackPanel::DestroyChildren() {
  if (retry_ != nullptr) {
    ::DestroyWindow(retry_);
    retry_ = nullptr;
  }
  if (panel_ != nullptr) {
    ::DestroyWindow(panel_);
    panel_ = nullptr;
  }
  if (font_ != nullptr) {
    ::DeleteObject(font_);
    font_ = nullptr;
  }
  if (retry_font_ != nullptr) {
    ::DeleteObject(retry_font_);
    retry_font_ = nullptr;
  }
  if (background_ != nullptr) {
    ::DeleteObject(background_);
    background_ = nullptr;
  }
  parent_ = nullptr;
}

void RenderFallbackPanel::Show(HWND parent, HWND cover, const std::wstring& text) {
  if (parent == nullptr) {
    return;
  }
  DestroyChildren();
  parent_ = parent;

  const int scale = SystemDpi();
  RECT client = {};
  ::GetClientRect(parent, &client);

  background_ = ::CreateSolidBrush(kPanelBackground);
  font_ = ::CreateFontW(-::MulDiv(14, scale, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                        L"Microsoft YaHei UI");
  retry_font_ = ::CreateFontW(-::MulDiv(14, scale, 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

  panel_ = ::CreateWindowExW(0, L"STATIC", text.c_str(),
                             WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 0, 0, client.right, client.bottom,
                             parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
  if (panel_ == nullptr) {
    LogRunnerLine("[render_health] gdi_panel unavailable CreateWindowExW failed");
    return;
  }
  ::SendMessageW(panel_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);

  retry_ = ::CreateWindowExW(0, L"BUTTON", L"重新检测渲染", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0,
                             0, ::MulDiv(160, scale, 96), ::MulDiv(32, scale, 96), parent,
                             reinterpret_cast<HMENU>(kRetryButtonId), ::GetModuleHandleW(nullptr), nullptr);
  if (retry_ != nullptr) {
    ::SendMessageW(retry_, WM_SETFONT, reinterpret_cast<WPARAM>(retry_font_), TRUE);
  }

  Reposition();
  // 压在 FlutterView 之上：两者是同一父窗口的兄弟，不显式抬到顶就会被它盖住。
  if (cover != nullptr) {
    ::SetWindowPos(panel_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (retry_ != nullptr) {
      ::SetWindowPos(retry_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
  }
  ::OutputDebugStringW((text + L"\n").c_str());
}

void RenderFallbackPanel::Hide() {
  DestroyChildren();
}

void RenderFallbackPanel::Reposition() {
  if (panel_ == nullptr || parent_ == nullptr) {
    return;
  }
  const int scale = SystemDpi();
  RECT client = {};
  ::GetClientRect(parent_, &client);
  const int margin = ::MulDiv(24, scale, 96);
  const int button_height = ::MulDiv(32, scale, 96);
  ::SetWindowPos(panel_, HWND_TOP, margin, margin, client.right - margin * 2,
                 client.bottom - margin * 2 - button_height - margin, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (retry_ != nullptr) {
    ::SetWindowPos(retry_, HWND_TOP, margin, client.bottom - margin - button_height,
                   ::MulDiv(160, scale, 96), button_height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }
}

RenderFallbackPanel::Command RenderFallbackPanel::OnCommand(WPARAM wparam) {
  if (retry_ == nullptr || LOWORD(wparam) != kRetryButtonId) {
    return Command::kNone;
  }
  return Command::kRetry;
}

HBRUSH RenderFallbackPanel::OnCtlColor(HDC dc, HWND control) {
  if (panel_ == nullptr || control != panel_) {
    return nullptr;
  }
  ::SetBkMode(dc, OPAQUE);
  ::SetTextColor(dc, kPanelText);
  ::SetBkColor(dc, kPanelBackground);
  return background_;
}
