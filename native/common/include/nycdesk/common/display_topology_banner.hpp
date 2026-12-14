// 显示拓扑告警的**文案**（面向用户的那两句话）—— 纯逻辑，不碰 OS，可被 ctest 钉住。
//
// 为什么文案不在桌面壳（apps/desktop_ui/windows/runner）里就地写：
//   * 那句话唯一的呈现方式是不经过 Flutter 的 GDI 子窗口（那种拓扑上 Flutter 画不出来），
//     所以它不可能被 widget 测试覆盖；放在 runner 里就等于「一条永远没人验的字符串」。
//   * 三种拓扑要写两句不同的话，而「哪一句配哪种拓扑」正是最容易写反的地方 —— 写反了
//     编译得过、现场也照样弹一条红条，只是把人引向错误的排查方向。
//   放这里之后，`tests/native/display_topology_test.cpp` 断言的是「这条事实出现在这句文案里」，
//   文案本身还能继续改得更清楚。
//
// 交替出现的两个事实（不要混为一谈，NYCD-255 现场就是第二种）：
//   * no_outputs   —— 一条活动输出都没有：WGC/DXGI 枚举不到输出，GDI 兜底也只有黑，
//                     **远程画面本身就是全黑**。该做的事：装虚拟显示器 / 接显示器。
//   * indirect_only —— 有输出、但没有直连输出：桌面上别的东西都在，只有 Flutter 窗口空白。
//                     该做的事：换成直连输出（或停用虚拟显示器）。
#ifndef NYCDESK_COMMON_DISPLAY_TOPOLOGY_BANNER_HPP_
#define NYCDESK_COMMON_DISPLAY_TOPOLOGY_BANNER_HPP_

#include <string>

#include "nycdesk/common/display_topology.hpp"

namespace nycdesk {
namespace detail {

/// 两句文案共用的「判定依据」尾巴：把三个计数原样说给用户，方便他转述给运维。
inline std::wstring DisplayTopologyBannerBasis(const DisplayTopology& summary) {
  return L"  判定依据：活动输出 " + std::to_wstring(summary.active) + L" 路，间接 " +
         std::to_wstring(summary.indirect) + L" 路、直连 " + std::to_wstring(summary.direct) + L" 路";
}

}  // namespace detail

/// 该拓扑下要显示的那句话；`kOk` 返回空串（调用方按空串决定不建窗口）。
inline std::wstring DisplayTopologyBannerText(const DisplayTopology& summary) {
  switch (summary.state) {
    case DisplayTopologyState::kNoOutputs:
      return L"本机当前没有任何显示输出（合盖/无显示器），远程画面会全黑；"
             L"装上 NYCDesk 虚拟显示器或接一台显示器后重启即可。" +
             detail::DisplayTopologyBannerBasis(summary);
    case DisplayTopologyState::kIndirectOnly:
      return L"检测到本机只有虚拟/间接显示器（如 ToDesk 虚拟显示器），Flutter 窗口（含本程序）会显示为空白；"
             L"启用物理显示器或改为直连输出后重启即可。" +
             detail::DisplayTopologyBannerBasis(summary);
    case DisplayTopologyState::kOk:
      break;
  }
  return std::wstring();
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_DISPLAY_TOPOLOGY_BANNER_HPP_
