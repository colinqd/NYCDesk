// Windows 侧显示拓扑**枚举**：QueryDisplayConfig 回答「活动输出里有没有直连输出」。
//
// 判定在 common/display_topology.hpp（纯逻辑、有单测）；这里只做 OS 枚举，
// 调用方拿到的仍是纯数据。分层的理由与 NYCD-243 的现场一样直接：
// 「哪些值算间接」「一条直连都没有才算」这类规则不能在两个进程里各写一份。
//
// 为什么 header-only 而不是 common 里的一个 .cpp：
//   * 调用方是两个**独立 CMake 工程**——宿主 exe（native/host/main.cpp，编在
//     native/win_media 那个工程里）与桌面壳 runner（apps/desktop_ui/windows）；
//   * 放进 nycdesk_common 会要求 win_media 的手写源清单跟一行（common_source_sync），
//     而 win_media 的目录预算已经 15880/16000 —— 这不是该占的 40 行；
//   * 新增一条平台契约（platform/*.hpp + 各平台实现）会在 Linux 上留一个永远返回空的
//     实现，而这条判据只有 Windows 有间接输出这个概念。
// 代价是代码会编进两个二进制各一份（几十行），换来的是判定只有一处、调用点各一行。
#ifndef NYCDESK_PLATFORM_DISPLAY_TOPOLOGY_WIN_HPP_
#define NYCDESK_PLATFORM_DISPLAY_TOPOLOGY_WIN_HPP_

#include <string>

#include "nycdesk/common/display_topology.hpp"

#if defined(_WIN32)
#include <cstdint>
#include <vector>

#include <windows.h>

namespace nycdesk {
namespace platform {

struct DisplayTopologyProbe {
  DisplayTopology topology;
  /// 每路活动输出一项，如 `VDisplay00=indirect-wired(16),DELL U2720Q=hdmi(5)`；无路径时 `none`。
  std::string outputs;
  /// QueryDisplayConfig 是否成功。false = 没测出来（不是「没有输出」），调用方不许据此下结论。
  bool measured = false;
};

namespace detail {

inline std::string Utf8FromWide(const wchar_t* wide) {
  if (wide == nullptr || wide[0] == L'\0') {
    return std::string();
  }
  const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) {
    return std::string();
  }
  std::string buffer(static_cast<std::size_t>(size), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer.data(), size, nullptr, nullptr);
  buffer.resize(static_cast<std::size_t>(size - 1));
  return buffer;
}

}  // namespace detail

/// 枚举活动显示路径。只问 QDC_ONLY_ACTIVE_PATHS：非活动路径（拔掉的虚拟显示器）不能顶替活动输出。
inline DisplayTopologyProbe ProbeDisplayTopology() {
  DisplayTopologyProbe probe;
  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
    return probe;
  }
  if (path_count == 0) {
    // 无头机 / 驱动没起来：没有任何活动输出。这不是「没测出来」，也不能再往下调
    // QueryDisplayConfig —— 实测传 0 条路径它返回 87（ERROR_INVALID_PARAMETER），
    // 会被误读成「枚举坏了」。结论是 active=0、indirect_only=false。
    probe.measured = true;
    probe.outputs = "none";
    return probe;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(),
                           nullptr) != ERROR_SUCCESS) {
    return probe;
  }
  paths.resize(path_count);

  std::vector<DisplayOutput> outputs;
  outputs.reserve(path_count);
  for (UINT32 i = 0; i < path_count; ++i) {
    const DISPLAYCONFIG_PATH_INFO& path = paths[i];
    // QDC_ONLY_ACTIVE_PATHS 只回活动路径，仍显式取一次 flag：判据的输入就是「活动」这两个字，
    // 将来换成全量枚举时这一行不用改。
    const bool active = (path.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0;

    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    std::string friendly = "unknown";
    if (::DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) {
      const std::string name = detail::Utf8FromWide(target.monitorFriendlyDeviceName);
      if (!name.empty()) {
        friendly = name;
      }
    }

    DisplayOutput output;
    output.technology = static_cast<std::int32_t>(target.outputTechnology);
    output.active = active;
    outputs.push_back(output);

    if (!probe.outputs.empty()) {
      probe.outputs += ",";
    }
    probe.outputs += friendly + "=" + DisplayOutputTechnologyName(output.technology) + "(" +
                     std::to_string(output.technology) + ")" + (active ? "" : ":inactive");
  }

  probe.topology = SummarizeDisplayTopology(outputs.data(), outputs.size());
  probe.measured = true;
  if (probe.outputs.empty()) {
    probe.outputs = "none";
  }
  return probe;
}

}  // namespace platform
}  // namespace nycdesk

#endif  // _WIN32

#endif  // NYCDESK_PLATFORM_DISPLAY_TOPOLOGY_WIN_HPP_
