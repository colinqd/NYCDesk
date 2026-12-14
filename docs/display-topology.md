---
status: current
as_of: 2026-12-13
owner: windows
scope: 无输出 / 只有间接输出两种拓扑下的现象、启动自证三态、提示文案与排障口径
---

# 显示拓扑：无输出、只有间接输出与正常（NYCD-243 / NYCD-255）

一台被控端能不能出画，取决于它的活动显示输出长什么样。这里的三态是**环境事实**，
不是我们的 bug，也不是可以靠改代码修掉的东西——但用户看到的症状（窗口空白 / 远端全黑）
和「App 坏了」一模一样，所以程序启动时必须自己说出来。

## 三态

判据是 `QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)` 返回的活动路径：

| 状态 | 条件 | 用户看到什么 | 该做什么 |
|---|---|---|---|
| `no_outputs` | 一条活动输出都没有 | 远端**整块全黑**：WGC `CreateForMonitor` 与 DXGI `EnumOutputs` 都失败，GDI 兜底也只有黑 | 装虚拟显示器 / 接一台显示器，然后重启 |
| `indirect_only` | 有活动输出，但没有直连输出 | 桌面别的程序正常，**Flutter 窗口（含本程序）空白** | 换成直连输出（Win+P → 扩展 / 仅电脑屏幕），或停用虚拟显示器 |
| `ok` | 至少一路直连输出 | 正常 | 不用管 |

活动输出里的 `DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED`（16）与
`DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL`（17）算间接；内屏（`0x80000000`）、
HDMI、DisplayPort、无线投屏（15）都算直连。**16/17 之外的未知值一律按直连处理**：
宁可漏报，也不要把一种新显示技术误报成虚拟显示器。

判据实现（纯逻辑、有单测）在 `native/common/include/nycdesk/common/display_topology.hpp`；
Windows 枚举在 `native/common/include/nycdesk/platform/display_topology_win.hpp`
（header-only：宿主与桌面壳是两个独立 CMake 工程，共用同一份枚举，不进平台目录）。

### 为什么是两件事，而不是「一个布尔 + 读数字」

`no_outputs` 与 `indirect_only` 的**建议动作相反**。一台没有任何输出的机器被告知
「启用物理显示器或改为直连输出」，用户会去 Win+P 里找一个不存在的显示器；一台只有间接输出的
机器被告知「装上虚拟显示器」，而它已经有一个了。所以这两种现场必须有两句文案，
日志里也必须有一个**名字**而不只是 `active=0` 这个数字。

## 无输出时 Flutter 窗口同样不出画

`no_outputs` 与 `indirect_only` 都会让「Flutter 窗口没有内容」这句话成立，但原因不同：
前者是**没有可呈现的输出**（连别的程序都没有画面），后者是**有输出、只是这条合成路径不呈现**。
排障时不要把两者混为一谈：`no_outputs` 下换渲染后端、换分辨率、改 Flutter 嵌入层都没有意义。

本机 2026-12-13 的现场就是 `no_outputs`：`QueryDisplayConfig` 四种 flag 全返回 0 条路径，
`SetDisplayConfig` 全返回 87；会话挂在 `WinDisc 1920×1080`（无显示器时的空头），
整屏采样 `avg_luma=0`；物理内屏 `IVO0621` 在 PnP 是 `Unknown`，`WmiMonitorID` 枚举不到已连显示器。
NYCD-243 的现场曾是 `indirect_only`（唯一活动输出是 ToDesk 虚拟显示器 `VDisplay00`），
两个现场相隔几周，说明同一台机器会在这两态之间来回跳；2026-12-14 该机内屏恢复
（`Integrated Monitor` 状态 OK、1920×1080 为主屏），同一份宿主二进制立刻改报
`host_display state=ok active=1 indirect=0 direct=1`——**三态是环境事实，会随合盖/接屏来回变**，
所以它每次启动都要重测，不能缓存。

## 装上间接显示驱动之后，拓扑会是 `indirect_only` —— 那正是我们要的状态

`plans/virtual-display.md` 的方案是给我们自己造一台间接显示输出。它一旦开始工作，
唯一的活动输出就是它，于是三态里落在 `indirect_only`：这不是误报，也不是「没修好」——

- 桌面合成恢复了：WGC `CreateForMonitor` / DXGI `EnumOutputs` 都能枚举到输出，
  远程画面里有 Chrome、记事本、资源管理器等一切**非 Flutter** 的内容；
- Flutter 窗口（含桌面壳自己）在这条拓扑上仍然不呈现，这与 NYCD-243 的现场一致，
  所以提示条那句话仍然如实，只是它现在说的是「本程序的面板看不见」，而不是「这台机器坏了」。

宿主侧因此用另一个键区分这两件事：`virtual=1` 表示活动输出里有 NYCDesk 自己的虚拟显示器
（判据见 `plans/virtual-display.md` §4）。`state=indirect_only virtual=1` 是**成功**形态；
`state=indirect_only virtual=0` 才是「别人的虚拟显示器、我们插不上手」。

## 启动自证

程序启动时自己说出来，而不是等用户报「白窗 / 全黑」：

- **宿主日志**（`%LOCALAPPDATA%\NYCDesk\host-*.log`）一行，`state=` 在最前：

  ```
  host_display state=ok active=1 indirect=0 direct=1 outputs=DELL U2720Q=hdmi(5)
  host_display state=indirect_only active=1 indirect=1 direct=0 outputs=VDisplay00=indirect-wired(16)
  host_display state=no_outputs active=0 indirect=0 direct=0 outputs=none
  ```

  枚举失败写 `host_display unavailable`——不把「没测出来」写成 `state=ok`，也不写成
  `state=no_outputs`（后者会让用户去找一个可能并不存在的问题）。
  NYCD-255 之前这里打的是 `indirect_only=1|0`，那个布尔说不出 `no_outputs`，已替换。

- **桌面壳顶部提示条**：深红底白字，文案由
  `native/common/include/nycdesk/common/display_topology_banner.hpp` 按状态给出——

  - `no_outputs`：「本机当前没有任何显示输出（合盖/无显示器），远程画面会全黑；
    装上 NYCDesk 虚拟显示器或接一台显示器后重启即可。」
  - `indirect_only`：「检测到本机只有虚拟/间接显示器（如 ToDesk 虚拟显示器），
    Flutter 窗口（含本程序）会显示为空白；启用物理显示器或改为直连输出后重启即可。」
  - `ok`：不显示。

  两句都带「判定依据：活动输出 N 路，间接 M 路、直连 K 路」，方便用户原话转述给运维。

  这条用 GDI 的 `STATIC` 子窗口画（`apps/desktop_ui/windows/runner/display_topology_probe.cpp`）：
  那两种拓扑上 Flutter 画不出任何东西，Dart 写的提示用户看不到。文案本身放在 common 是为了
  能被 `tests/native/display_topology_test.cpp` 钉住——它唯一的呈现面是 GDI，widget 测试够不到它。

## 怎么办

1. `no_outputs`：先确认是不是合盖/拔线。能立刻恢复画面的两条路都在 `plans/virtual-display.md`：
   §7 的「阶段 0」（**用户自己**装一个带虚拟屏的远控）与 §8 的阶段 C（装上我们自己的虚拟显示器）。
   **不许借第三方驱动的签名去建它的设备节点**——那是别人的驱动，属越界（Captain 2026-12-14）。
   阶段 C 要管理员，做之前必须先确认还有一条**不依赖显示**的通道（SSH），否则装完没起来就彻底失联。
2. `indirect_only`：接入物理显示器（Win+P → 扩展 / 仅电脑屏幕），或停用虚拟显示器，然后重启 App。
3. 如果状态是 `ok` 却仍然空白，那就不是这条判据。用
   `tests/hil/gcad0/probe/window_region_compare.cpp` 的 `region_compare` 结论继续分层：
   `no-content`（窗口里没有内容）/ `window-only-content`（内容在窗口表面没进合成）/
   `display-only-content`（窗口级捕获路径坏了）/ `all-content`（抓屏本身正常）。

## 未验证

- `no_outputs` 下提示条的**可见性**没验过：那台机器现在整屏纯黑，GDI 子窗口画上去也读不回来
  （抓屏只有黑）。所以这一态的判据以宿主日志那一行为准，提示条只当「用户接了显示器之后能看见」。
- 没有在物理内屏 / 直连输出下复测过，所以「间接显示拓扑 → 不呈现」目前是**强相关 + 与上游
  同类问题一致**（flutter/flutter#149709），不是本机因果闭环。复测需要用户在场改显示配置；
  远程会话里动显示配置有掉线风险，不在自动化流程里做。
