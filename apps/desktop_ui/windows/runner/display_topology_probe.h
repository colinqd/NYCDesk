#ifndef RUNNER_DISPLAY_TOPOLOGY_PROBE_H_
#define RUNNER_DISPLAY_TOPOLOGY_PROBE_H_

#include <windows.h>

#include <string>

#include "nycdesk/common/display_topology.hpp"
#include "nycdesk/platform/display_topology_win.hpp"

// 启动自证（桌面壳这一侧）：枚举活动显示路径，回答「这台机器还能不能出画」。
//
// 为什么非要在 runner 里、并且用 GDI 画提示：NYCD-243 的现场是 Flutter 窗口整块空白，
// 而空白的原因正是唯一的活动输出是 ToDesk 虚拟显示器（间接输出）——Flutter/ANGLE 的
// EGL 窗口表面经 DWM 呈现，在间接输出上不呈现。同一台机器上 Chrome、记事本、Capy 都正常，
// 所以在用户眼里这就是我们 App 的 bug。启动时问一次系统，能把「环境」和「我们的 bug」分开。
// Dart 画在同一条不呈现的表面上，用户什么也看不到，所以提示只能用 GDI 子窗口。
//
// 一条活动输出都没有（合盖/无显示器）是**另一件事**：那时连别的程序都抓不到画面，
// 远程看到的是整块黑。两种拓扑的文案不同，见 common/display_topology_banner.hpp。
//
// 枚举实现与宿主共用（nycdesk/platform/display_topology_win.hpp），判定在
// nycdesk/common/display_topology.hpp —— 两个进程各写一份的话，规则迟早会漂。
nycdesk::platform::DisplayTopologyProbe ProbeDisplayTopology();

// 顶部警告条：无输出 / 只有间接输出时创建，盖在 FlutterView 之上。
//
// 这条提示只在这两种拓扑下有意义，而两种拓扑下 Flutter 都不出画（见 docs/display-topology.md），
// 所以它必须是 GDI 子窗口，文案在 nycdesk/common/display_topology_banner.hpp（可被单测钉住）。
class DisplayTopologyBanner {
 public:
  DisplayTopologyBanner() = default;
  ~DisplayTopologyBanner();
  DisplayTopologyBanner(const DisplayTopologyBanner&) = delete;
  DisplayTopologyBanner& operator=(const DisplayTopologyBanner&) = delete;

  // 只在**测出来**的 no_outputs / indirect_only 时创建；kOk 与「没测出来」都不做任何事
  // （handle() 保持空）。传整个 probe 而不是 topology：枚举失败时的默认拓扑就是 no_outputs，
  // 只看 topology 会凭空弹出一条「没有任何显示输出」。
  void MaybeShow(HWND parent, const nycdesk::platform::DisplayTopologyProbe& probe);
  // 父窗口尺寸/DPI 变化后重新贴顶：条子的高度按当前 DPI 算，宽度跟客户区走。
  void Reposition();
  HWND handle() const { return banner_; }
  // 父窗口收到 WM_CTLCOLORSTATIC 时转进来；不是本条子窗口就返回 nullptr，让默认绘制接手。
  HBRUSH OnCtlColor(HDC dc, HWND control);

 private:
  HWND parent_ = nullptr;
  HWND banner_ = nullptr;
  HBRUSH background_ = nullptr;
  HFONT font_ = nullptr;
  int height_ = 0;
};

#endif  // RUNNER_DISPLAY_TOPOLOGY_PROBE_H_
