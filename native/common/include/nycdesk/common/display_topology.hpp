// 「这台机器上还有没有直连显示输出」的判据 —— 纯逻辑，不碰 OS。
//
// 为什么需要：NYCD-243 的现场是「Flutter 窗口整块空白，同一台机器上 Chrome / 记事本正常」。
// 归因结果是唯一的活动输出是 ToDesk 虚拟显示器（DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED），
// Flutter/ANGLE 的 EGL 窗口表面经 DWM 呈现，在间接输出上不呈现。这类机器在用户侧真实存在
// （远程运维机、云桌面、无头主机 + 虚拟显示器），症状却像应用 bug，所以启动时要自己说出来。
//
// 分类放在 common、枚举放在 runner：本文件不 include windows.h（common 也要在 Linux/MinGW 下编），
// 技术值取 wingdi.h 里的数字常量。放进 common 的另一个理由是**判据要能用假数据测**——
// 「只有间接输出必须报」和「有直连输出必须不报」是两条会写反的规则，不能只靠一台机器的现场验证。
#ifndef NYCDESK_COMMON_DISPLAY_TOPOLOGY_HPP_
#define NYCDESK_COMMON_DISPLAY_TOPOLOGY_HPP_

#include <cstddef>
#include <cstdint>
#include <string>

namespace nycdesk {

/// DISPLAYCONFIG_OUTPUT_TECHNOLOGY 里的间接输出（wingdi.h:2823-2826）。
/// 只有这两个值算间接：它们是「由另一个进程/另一块 GPU 呈现后转发过来」的显示（IDD）。
constexpr std::int32_t kOutputTechnologyIndirectWired = 16;
constexpr std::int32_t kOutputTechnologyIndirectVirtual = 17;
/// 内屏（笔记本自带面板）。它不是间接输出，但也不常出现在远控场景里。
constexpr std::int32_t kOutputTechnologyInternal = static_cast<std::int32_t>(0x80000000u);

/// 一路显示输出：`DISPLAYCONFIG_TARGET_DEVICE_NAME.outputTechnology` 与它在活动路径里与否。
struct DisplayOutput {
  std::int32_t technology = 0;
  bool active = false;
};

struct DisplayTopology {
  int active = 0;    ///< 活动路径数（所有技术值）
  int indirect = 0;  ///< 其中间接输出的路数
  int direct = 0;    ///< 其中其余（内屏/HDMI/DP/无线投屏都是直连，见 IsIndirectOutputTechnology）
  /// 有活动输出，且一个直连输出都没有。
  /// 「一个活动输出都没有」（无头机、拔线、驱动没起来）判 false：那不是「只有虚拟显示器」，
  /// 套同一句提示会把用户引到错误的排查方向。
  bool indirect_only = false;
};

inline bool IsIndirectOutputTechnology(std::int32_t technology) {
  return technology == kOutputTechnologyIndirectWired ||
         technology == kOutputTechnologyIndirectVirtual;
}

inline DisplayTopology SummarizeDisplayTopology(const DisplayOutput* outputs, std::size_t count) {
  DisplayTopology summary;
  for (std::size_t i = 0; i < count; ++i) {
    if (!outputs[i].active) {
      continue;
    }
    if (IsIndirectOutputTechnology(outputs[i].technology)) {
      ++summary.indirect;
    } else {
      ++summary.direct;
    }
    ++summary.active;
  }
  summary.indirect_only = summary.active > 0 && summary.direct == 0;
  return summary;
}

/// 日志用短名。这里只列到「能让人看懂现场」的程度，未知值一律 "other"（数字另行打出来）。
inline const char* DisplayOutputTechnologyName(std::int32_t technology) {
  switch (technology) {
    case kOutputTechnologyIndirectWired:
      return "indirect-wired";
    case kOutputTechnologyIndirectVirtual:
      return "indirect-virtual";
    case kOutputTechnologyInternal:
      return "internal";
    case 0:
      return "uninitialized";
    case 4:
      return "dvi";
    case 5:
      return "hdmi";
    case 10:
      return "displayport-external";
    case 11:
      return "displayport-embedded";
    case 15:
      return "miracast";
    default:
      return "other";
  }
}

/// 日志行的键值段。宿主（`host_display ...`）与桌面壳（`[display_topology] ...`）共用同一段，
/// 各自只加自己的前缀：两边各写一份 format 的话，现场就多出两种 grep 法，还会慢慢漂移。
inline std::string FormatDisplayTopologySummary(const DisplayTopology& summary, const std::string& outputs) {
  return std::string("indirect_only=") + (summary.indirect_only ? "1" : "0") +
         " active=" + std::to_string(summary.active) + " indirect=" + std::to_string(summary.indirect) +
         " direct=" + std::to_string(summary.direct) + " outputs=" + (outputs.empty() ? "none" : outputs);
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_DISPLAY_TOPOLOGY_HPP_
