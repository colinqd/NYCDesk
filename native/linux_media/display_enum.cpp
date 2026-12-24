// RandR 屏表实现（只产数据，不做坐标数学）。
//
// 三条枚举路径按 RandR 能力退化，顺序就是可靠性顺序：
//   1. RandR ≥1.5 的 Monitor 模型（XRRGetMonitors）：一个 monitor 可以横跨多个 output，
//      这正对应「一块屏」的概念，也是 xrandr --setmonitor 与混合 DPI 的布局来源；
//   2. RandR ≥1.2 的 CRTC：老服务器（含一部分自制 X server）没有 Monitor 模型，
//      按「已连接且绑定了 CRTC 的 output」逐块取几何，主屏取 XRRGetOutputPrimary；
//   3. 没有 RandR：整块 screen 当一块屏。这时多屏信息本来就拿不到，报一块屏比报空表诚实
//      —— 空表会让上层以为「这台机器没有显示器」。
//
// 为什么用 XRRGetMonitors(get_active=True)：False 只返回显式定义的 monitor
// （典型是 xrandr --setmonitor 手设的），完全没设过的普通桌面会得到 0 个，
// 那就退化成「一块屏都没有」。True 会额外把驱动按活动 output 生成的 monitor 一起返回。

#include "display_enum.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "x11_display_opener.hpp"
#include "x11_internal.hpp"
#include "x11_io_guard.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

bool HasMonitorApi(Display* display) noexcept {
  int major = 0;
  int minor = 0;
  if (XRRQueryVersion(display, &major, &minor) == 0) {
    return false;
  }
  return major > 1 || (major == 1 && minor >= 5);
}

std::string AtomName(Display* display, Atom atom) {
  char* name = XGetAtomName(display, atom);
  if (name == nullptr) {
    return std::string();
  }
  std::string result(name);
  XFree(name);
  return result;
}

std::vector<MonitorGeometry> FromMonitorModel(Display* display, Window root) {
  int count = 0;
  XRRMonitorInfo* monitors = XRRGetMonitors(display, root, True, &count);
  if (monitors == nullptr) {
    return {};
  }

  std::vector<MonitorGeometry> result;
  result.reserve(static_cast<std::size_t>(count));
  for (int index = 0; index < count; ++index) {
    const XRRMonitorInfo& source = monitors[index];
    // 尺寸为 0 的 monitor（驱动占位 / 断开但未移除）不参与：后端会建出 0×0 的缓冲。
    if (source.width <= 0 || source.height <= 0) {
      continue;
    }
    MonitorGeometry monitor;
    monitor.name = AtomName(display, source.name);
    monitor.x = source.x;
    monitor.y = source.y;
    monitor.width = static_cast<std::uint32_t>(source.width);
    monitor.height = static_cast<std::uint32_t>(source.height);
    monitor.primary = source.primary != 0;
    result.push_back(std::move(monitor));
  }
  XRRFreeMonitors(monitors);
  return result;
}

std::vector<MonitorGeometry> FromCrtcs(Display* display, Window root) {
  XRRScreenResources* resources = XRRGetScreenResourcesCurrent(display, root);
  if (resources == nullptr) {
    return {};
  }

  const Atom primary_output = XRRGetOutputPrimary(display, root);
  std::vector<MonitorGeometry> result;
  for (int index = 0; index < resources->noutput; ++index) {
    XRROutputInfo* output = XRRGetOutputInfo(display, resources, resources->outputs[index]);
    if (output == nullptr) {
      continue;  // 单个 output 查不到就跳过，不让整表枚举失败
    }
    // connection != RR_Connected：物理上没插线（或驱动未启用），它的 CRTC 可能是别的
    // output 的历史残留，取进来会出现两块重叠的屏。
    // crtc == 0 就是 X11 的 None：本文件在包含 X 头之后取消了 None 宏（见 x11_internal.hpp），
    // 这里用 0 而不是 None，语义不变（XID 的空值恒为 0）。
    if (output->connection != RR_Connected || output->crtc == 0) {
      XRRFreeOutputInfo(output);
      continue;
    }
    XRRCrtcInfo* crtc = XRRGetCrtcInfo(display, resources, output->crtc);
    if (crtc == nullptr) {
      XRRFreeOutputInfo(output);
      continue;
    }
    if (crtc->width > 0 && crtc->height > 0) {
      MonitorGeometry monitor;
      monitor.name = output->name != nullptr ? std::string(output->name) : std::string();
      monitor.x = crtc->x;
      monitor.y = crtc->y;
      monitor.width = crtc->width;
      monitor.height = crtc->height;
      monitor.primary = resources->outputs[index] == primary_output;
      result.push_back(std::move(monitor));
    }
    XRRFreeCrtcInfo(crtc);
    XRRFreeOutputInfo(output);
  }
  XRRFreeScreenResources(resources);
  return result;
}

std::vector<MonitorGeometry> FromScreen(Display* display) {
  const int screen = DefaultScreen(display);
  const int width = DisplayWidth(display, screen);
  const int height = DisplayHeight(display, screen);
  if (width <= 0 || height <= 0) {
    return {};
  }
  MonitorGeometry monitor;
  monitor.name = "screen";
  monitor.x = 0;
  monitor.y = 0;
  monitor.width = static_cast<std::uint32_t>(width);
  monitor.height = static_cast<std::uint32_t>(height);
  // 没有 RandR 就没有主屏概念；标 true 是「唯一一块屏就是主屏」这个事实，不是猜的。
  monitor.primary = true;
  return {monitor};
}

// 主屏排在最前，其余按 (x, y) 升序：同一布局下 id 恒定，
// 布局变化时只影响真的挪过位置的屏（与 win_media/display_win.cpp 同一规则）。
bool MonitorOrder(const MonitorGeometry& lhs, const MonitorGeometry& rhs) noexcept {
  if (lhs.primary != rhs.primary) {
    return lhs.primary;
  }
  if (lhs.x != rhs.x) {
    return lhs.x < rhs.x;
  }
  return lhs.y < rhs.y;
}

// 已经持有连接时的枚举入口（由 X11CaptureBackend 复用，省掉一次 connect/close）。
std::vector<MonitorGeometry> EnumerateMonitorsOn(Display* display) {
  if (display == nullptr) {
    return {};
  }
  const Window root = RootWindow(display, DefaultScreen(display));

  std::vector<MonitorGeometry> monitors;
  if (HasMonitorApi(display)) {
    monitors = FromMonitorModel(display, root);
  }
  if (monitors.empty()) {
    monitors = FromCrtcs(display, root);
  }
  if (monitors.empty()) {
    monitors = FromScreen(display);
  }

  std::sort(monitors.begin(), monitors.end(), MonitorOrder);
  std::uint32_t next_id = 1;
  for (MonitorGeometry& monitor : monitors) {
    monitor.id = next_id;
    ++next_id;
  }
  return monitors;
}

}  // namespace

std::vector<MonitorGeometry> EnumerateMonitors() {
  // 枚举自己开连接、发 RandR 请求：X server 在枚举窗口消失时同样会触发 IO 错误，
  // 没有守卫就是整个进程 exit(1)（NYCD-352 F-08）。
  InstallXioHandler();
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    return {};
  }
  Display* display = OpenDisplayOnce();
  if (display == nullptr) {
    return {};
  }
  std::vector<MonitorGeometry> monitors = EnumerateMonitorsOn(display);
  XCloseDisplay(display);
  return monitors;
}

const MonitorGeometry* FindMonitor(const std::vector<MonitorGeometry>& monitors, std::uint32_t display_id) noexcept {
  if (monitors.empty()) {
    return nullptr;
  }
  if (display_id == 0) {
    for (const MonitorGeometry& monitor : monitors) {
      if (monitor.primary) {
        return &monitor;
      }
    }
    // 没有一块自称主屏 → 退回第一块（排序后它就是最左上的那块），
    // 别让「0 = 主屏」在表非空时变成空指针。
    return &monitors.front();
  }
  for (const MonitorGeometry& monitor : monitors) {
    if (monitor.id == display_id) {
      return &monitor;
    }
  }
  return nullptr;
}

std::vector<DisplayInfo> ToDisplayInfos(const std::vector<MonitorGeometry>& monitors) {
  // 主屏原点做平移基准：wire 上没有 primary 位，(0,0) 就是三端约定的「主屏」判据
  // （docs/contracts.md §4）。X11 的根坐标恒从 (0,0) 起，主屏在右边时不移就会让
  // 主控端把最左边的副屏当成主屏。
  std::int32_t origin_x = 0;
  std::int32_t origin_y = 0;
  for (const MonitorGeometry& monitor : monitors) {
    if (monitor.primary) {
      origin_x = monitor.x;
      origin_y = monitor.y;
      break;
    }
  }

  std::vector<DisplayInfo> displays;
  displays.reserve(monitors.size());
  for (const MonitorGeometry& monitor : monitors) {
    DisplayInfo display;
    display.id = monitor.id;
    display.name = monitor.name;
    // int64 中间量：X11 坐标不会溢出，但这条路径的输入也可能来自测试构造的坏几何。
    display.x = static_cast<std::int32_t>(static_cast<std::int64_t>(monitor.x) - origin_x);
    display.y = static_cast<std::int32_t>(static_cast<std::int64_t>(monitor.y) - origin_y);
    display.width = monitor.width;
    display.height = monitor.height;
    // 见 display_enum.hpp 的「X11 与 Windows 的两处语义差异」：X11 没有按显示器生效的
    // 缩放，如实报 1.0 / 96dpi，不拿 RandR 的标称毫米尺寸猜一个 scale。
    display.dpi_x = 96;
    display.dpi_y = 96;
    display.scale = 1.0f;
    display.primary = monitor.primary;
    displays.push_back(std::move(display));
  }
  return displays;
}

}  // namespace linux_media

namespace platform {

std::vector<DisplayInfo> EnumerateDisplays() {
  // 每次现开一次连接：布局可能在会话进行中被改（热插拔/分辨率切换），
  // 缓存一张表会让「屏选了但抓不到」变成难查的状态问题。
  return linux_media::ToDisplayInfos(linux_media::EnumerateMonitors());
}

}  // namespace platform
}  // namespace nycdesk
