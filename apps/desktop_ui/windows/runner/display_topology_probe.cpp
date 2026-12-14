#include "display_topology_probe.h"

#include <cstdio>

#include "nycdesk/common/display_topology_banner.hpp"
#include "nycdesk/platform/display_topology_win.hpp"

namespace {

// 提示条配色：深红底白字。这条不是「通知」，是「你的窗口可能整块空白」，
// 用系统默认灰底会和普通窗口混在一起，用户不会多看一眼。
constexpr COLORREF kBannerBackground = RGB(153, 27, 27);
constexpr COLORREF kBannerText = RGB(255, 255, 255);

// 日志行刻意全 ASCII：stderr 在中文控制台上按 CP936 解码，UTF-8 写进去就是乱码，
// 而这条日志的价值就在「原样贴给别人看」。面向用户的中文在提示条里（宽字符）。
// 文案本身在 nycdesk/common/display_topology_banner.hpp —— 那是唯一能被单测钉住的位置。
void LogLine(const std::string& line) {
  std::fprintf(stderr, "%s\n", line.c_str());
  ::OutputDebugStringA((line + "\n").c_str());
}

}  // namespace

nycdesk::platform::DisplayTopologyProbe ProbeDisplayTopology() {
  nycdesk::platform::DisplayTopologyProbe probe = nycdesk::platform::ProbeDisplayTopology();
  if (!probe.measured) {
    // 没测出来就说没测出来：既不打 state=ok（那是「有直连输出」的意思，会误导），
    // 也不弹提示条。枚举失败本身在字段里查（无桌面会话、驱动未就绪）。
    LogLine("[display_topology] unavailable");
    return probe;
  }
  LogLine("[display_topology] " +
          nycdesk::FormatDisplayTopologySummary(probe.topology, probe.outputs));
  return probe;
}

DisplayTopologyBanner::~DisplayTopologyBanner() {
  if (banner_ != nullptr) {
    ::DestroyWindow(banner_);
  }
  if (font_ != nullptr) {
    ::DeleteObject(font_);
  }
  if (background_ != nullptr) {
    ::DeleteObject(background_);
  }
}

void DisplayTopologyBanner::MaybeShow(HWND parent, const nycdesk::platform::DisplayTopologyProbe& probe) {
  // 没测出来就不弹：枚举失败时的默认拓扑是 no_outputs，照着弹会凭空告诉用户「没有任何显示输出」。
  // 这个判断放在这里而不是调用点，是因为调用点只有一个却容易再长出一个。
  if (parent == nullptr || banner_ != nullptr || !probe.measured) {
    return;
  }
  const std::wstring text = nycdesk::DisplayTopologyBannerText(probe.topology);
  if (text.empty()) {
    return;
  }

  // 系统 DPI 足够：条子的宽度跟客户区走，高度只是装饰性的；不做 per-monitor 换算
  // 是为了不引入 GetDpiForWindow 的 SDK 版本依赖。
  int scale = 96;
  if (HDC screen = ::GetDC(nullptr)) {
    const int dpi = ::GetDeviceCaps(screen, LOGPIXELSY);
    ::ReleaseDC(nullptr, screen);
    if (dpi > 0) {
      scale = dpi;
    }
  }
  height_ = ::MulDiv(64, scale, 96);

  RECT client = {};
  ::GetClientRect(parent, &client);

  background_ = ::CreateSolidBrush(kBannerBackground);
  font_ = ::CreateFontW(-::MulDiv(14, scale, 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                        L"Microsoft YaHei UI");
  banner_ = ::CreateWindowExW(0, L"STATIC", text.c_str(), WS_CHILD | WS_VISIBLE | SS_CENTER, 0, 0, client.right,
                              height_, parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
  if (banner_ == nullptr) {
    LogLine("[display_topology] banner unavailable CreateWindowExW failed");
    return;
  }
  parent_ = parent;
  ::SendMessageW(banner_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
  // HWND_TOP：FlutterView 是同一父窗口的兄弟，不显式抬到顶就会被它盖住。
  ::SetWindowPos(banner_, HWND_TOP, 0, 0, client.right, height_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  ::OutputDebugStringW((text + L"\n").c_str());
}

void DisplayTopologyBanner::Reposition() {
  if (banner_ == nullptr || parent_ == nullptr) {
    return;
  }
  RECT client = {};
  ::GetClientRect(parent_, &client);
  ::SetWindowPos(banner_, HWND_TOP, 0, 0, client.right, height_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

HBRUSH DisplayTopologyBanner::OnCtlColor(HDC dc, HWND control) {
  if (banner_ == nullptr || control != banner_) {
    return nullptr;
  }
  ::SetBkMode(dc, OPAQUE);
  ::SetTextColor(dc, kBannerText);
  ::SetBkColor(dc, kBannerBackground);
  return background_;
}
