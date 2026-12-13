---
status: current
as_of: 2026-12-13
owner: windows
scope: 间接显示（虚拟显示器）拓扑下 Flutter 窗口不呈现的现象、启动自证与排障口径
---

# 间接显示拓扑下的窗口呈现（NYCD-243）

## 现象

被控端窗口在远端整块空白（白或黑），**同一台机器上 Chrome、记事本、Capy 等窗口正常**，
抓屏链路本身也能读到它们的内容。引擎侧却一切正常：present 事件成对出现、
`didSendFirstFrameRasterizedEvent` 为 true、`ext.flutter.inspector.screenshot` 能取到真实 UI。
也就是说：**引擎画了、也 present 了，但窗口表面没有进入 DWM 合成**。

## 判据

`QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)` 返回的活动输出里**没有任何直连输出**，只有间接显示：

- `DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED`（16）
- `DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL`（17）

典型现场是 ToDesk / 云桌面的虚拟显示器，物理内屏同时处于 Off。这类机器上 Flutter 的
Windows 嵌入层（EGL/ANGLE 窗口表面 → DWM）不呈现窗口表面；同机其它程序的合成路径不受影响，
所以看起来像应用自己的 bug。

判据实现（纯逻辑、有单测）在 `native/common/include/nycdesk/common/display_topology.hpp`；
Windows 枚举在 `native/common/include/nycdesk/platform/display_topology_win.hpp`
（header-only：宿主与桌面壳是两个独立 CMake 工程，共用同一份枚举，不进平台目录）。

「只有间接输出」的完整条件是：**有活动输出，且一条直连输出都没有**。下面两种都不报：

- 一个活动输出都没有（无头机、驱动没起来）——那不是「只有虚拟显示器」；
- 内屏 / HDMI / DisplayPort / 无线投屏中有任何一个在活动路径里——Flutter 在它们上面能正常呈现。

## 启动自证

程序启动时自己说出来，而不是等用户报「白窗」：

- **宿主日志**（`%LOCALAPPDATA%\NYCDesk\host-*.log`）一行：
  `host_display indirect_only=1 active=1 indirect=1 direct=0 outputs=VDisplay00=indirect-wired(16)`。
  枚举失败写 `host_display unavailable`——不把「没测出来」写成 `indirect_only=0`。
- **桌面壳顶部提示条**：深红底白字，「检测到本机只有虚拟/间接显示器（如 ToDesk 虚拟显示器），
  Flutter 窗口（含本程序）会显示为空白；启用物理显示器或改为直连输出后重启即可」。
  这条用 GDI 的 `STATIC` 子窗口画（`apps/desktop_ui/windows/runner/display_topology_probe.cpp`）：
  那种机器上 Flutter 画不出任何东西，Dart 写的提示用户看不到。

## 怎么办

1. 接入物理显示器（Win+P → 扩展 / 仅电脑屏幕），或停用虚拟显示器，然后重启 App。
2. 如果接了直连输出仍然空白，那就不是这条判据。用
   `tests/hil/gcad0/probe/window_region_compare.cpp` 的 `region_compare` 结论继续分层：
   `no-content`（窗口里没有内容）/ `window-only-content`（内容在窗口表面没进合成）/
   `display-only-content`（窗口级捕获路径坏了）/ `all-content`（抓屏本身正常）。

## 未验证

没有在物理内屏 / 直连输出下复测过，所以「间接显示拓扑 → 不呈现」目前是**强相关 + 与上游
同类问题一致**（flutter/flutter#149709），不是本机因果闭环。复测需要用户在场改显示配置；
远程会话里动显示配置有掉线风险，不在自动化流程里做。
