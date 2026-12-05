// 显示器枚举 + DPI 采集（只产数据，不做坐标数学）。
//
// 坐标换算、主屏判定后的点击位置、缩放比例对相对位移的影响，全部在
// native/common/display_map.cpp（有一整套单测）。本文件只回答一个问题：
// 「现在这台机器上接了哪几块屏，各自在哪、多大、多少 dpi」。
//
// 两个必须踩准的点：
//   1. 进程必须先声明 PER_MONITOR_AWARE_V2，否则 GetMonitorInfo / GetDpiForMonitor 返回
//      的是被系统缩放后的逻辑值 —— 4K + 150% 时物理宽度 3840 会报成 2560，
//      GDI 也只会抓 2560×1440 的一块，与 WGC（永远是物理像素）对不上；
//   2. 显示器 id 必须**稳定**。EnumDisplayMonitors 的顺序不保证跨启动一致，
//      上下键一换（副屏挪到左边）就可能整表重排；所以排序后按「主屏优先 + x + y」分配 1..N。

#include "win_internal.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include "nycdesk/platform/display.hpp"

namespace nycdesk {
namespace media {
namespace win {
namespace {

// 传给 EnumDisplayMonitors 回调的收集器。
struct CollectContext {
  std::vector<MonitorRecord>* out{nullptr};
};

std::string ToUtf8(const wchar_t* text) {
  if (text == nullptr) {
    return std::string();
  }
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return std::string();
  }
  // 按 needed 分配（含结尾 NUL），转换完再缩掉 NUL：少给一个字节会让
  // WideCharToMultiByte 直接失败返回 0，显示器名字变成空串。
  std::string result(static_cast<std::size_t>(needed), '\0');
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), needed, nullptr, nullptr);
  if (written <= 0) {
    return std::string();
  }
  result.resize(static_cast<std::size_t>(written - 1));
  return result;
}

// 主屏排在最前，其余按 (x, y) 升序：同一布局下 id 恒定，跨布局变化时只影响发生位移的屏。
bool MonitorOrder(const MonitorRecord& lhs, const MonitorRecord& rhs) {
  if (lhs.info.primary != rhs.info.primary) {
    return lhs.info.primary;
  }
  if (lhs.rect.left != rhs.rect.left) {
    return lhs.rect.left < rhs.rect.left;
  }
  return lhs.rect.top < rhs.rect.top;
}

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC /*device_context*/, LPRECT /*monitor_rect*/, LPARAM param) {
  auto* context = reinterpret_cast<CollectContext*>(param);
  if (context == nullptr || context->out == nullptr) {
    return FALSE;
  }

  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (::GetMonitorInfoW(monitor, &info) == FALSE) {
    return TRUE;  // 单块屏查不到就跳过，不要让整表枚举失败
  }

  MonitorRecord record;
  record.monitor = monitor;
  record.rect = info.rcMonitor;
  record.info.id = 0;  // 排序后再分配
  record.info.name = ToUtf8(info.szDevice);
  record.info.x = info.rcMonitor.left;
  record.info.y = info.rcMonitor.top;
  record.info.width = static_cast<std::uint32_t>(info.rcMonitor.right - info.rcMonitor.left);
  record.info.height = static_cast<std::uint32_t>(info.rcMonitor.bottom - info.rcMonitor.top);
  record.info.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;

  UINT dpi_x = 96;
  UINT dpi_y = 96;
  if (SUCCEEDED(::GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y))) {
    record.info.dpi_x = dpi_x;
    record.info.dpi_y = dpi_y;
    record.info.scale = static_cast<float>(dpi_x) / 96.0f;
  } else {
    // 拿不到 DPI 时按 96 处理并保留 scale=1.0：宁可报「未缩放」也不要猜一个 1.25
    // —— 猜大/猜小都会让相对位移的灵敏度整体偏。
    record.info.dpi_x = 96;
    record.info.dpi_y = 96;
    record.info.scale = 1.0f;
  }

  // 尺寸为 0 的屏（驱动占位 / 断开但未移除）不参与采集，否则后端会建出 0×0 的表面。
  if (record.info.width == 0 || record.info.height == 0) {
    return TRUE;
  }

  context->out->push_back(record);
  return TRUE;
}

}  // namespace

void EnsureDpiAwareness() noexcept {
  // 用函数内 static 做一次性初始化（DLL 与 EXE 都可能调用，thread-safe 由语言保证）。
  static const bool initialized = []() noexcept {
    // 失败通常只有一个原因：宿主进程已经用别的模式声明过了（例如被 Electron 拉起）。
    // 这时不能强行改，改了会破坏宿主的窗口布局；保持原状并让上层从 DPI 数据里看出来。
    if (::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) == FALSE) {
      return false;
    }
    return true;
  }();
  (void)initialized;
}

std::vector<MonitorRecord> EnumerateMonitors() {
  EnsureDpiAwareness();

  std::vector<MonitorRecord> monitors;
  CollectContext context;
  context.out = &monitors;
  if (::EnumDisplayMonitors(nullptr, nullptr, &CollectMonitor, reinterpret_cast<LPARAM>(&context)) == FALSE) {
    return monitors;
  }

  std::sort(monitors.begin(), monitors.end(), MonitorOrder);
  std::uint32_t next_id = 1;
  for (auto& record : monitors) {
    record.info.id = next_id;
    ++next_id;
  }
  return monitors;
}

Status BeginCaptureInit(const CaptureRequest& request, MonitorRecord* target) {
  EnsureDpiAwareness();
  return ResolveCaptureTarget(request, target);
}

Status ResolveCaptureTarget(const CaptureRequest& request, MonitorRecord* target) {
  if (target == nullptr) {
    return Status::InvalidArgument;
  }
  const std::vector<MonitorRecord> monitors = EnumerateMonitors();
  const MonitorRecord* found = FindMonitor(monitors, request.display_id);
  if (found == nullptr) {
    return Status::NotFound;
  }
  *target = *found;
  return Status::Ok;
}

const MonitorRecord* FindMonitor(const std::vector<MonitorRecord>& monitors, std::uint32_t display_id) noexcept {
  if (monitors.empty()) {
    return nullptr;
  }
  if (display_id == 0) {
    for (const auto& record : monitors) {
      if (record.info.primary) {
        return &record;
      }
    }
    // 没有一块自称主屏（虚拟显示器驱动常见）→ 退回第一块，别让「0 = 主屏」变成空指针。
    return &monitors.front();
  }
  for (const auto& record : monitors) {
    if (record.info.id == display_id) {
      return &record;
    }
  }
  return nullptr;
}

std::vector<DisplayInfo> ToDisplayInfos(const std::vector<MonitorRecord>& monitors) {
  std::vector<DisplayInfo> infos;
  infos.reserve(monitors.size());
  for (const auto& record : monitors) {
    infos.push_back(record.info);
  }
  return infos;
}

}  // namespace win
}  // namespace media

namespace platform {

std::vector<DisplayInfo> EnumerateDisplays() {
  // 直接复用 win:: 的实现：排序/id 分配只保留一份，避免平台 facade 与捕获后端各生成一套 id。
  return media::win::ToDisplayInfos(media::win::EnumerateMonitors());
}

}  // namespace platform
}  // namespace nycdesk
