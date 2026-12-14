# NYCD-262 Flutter 窗口空白（同屏其它窗口正常）：判据、复现边界与自动降级

## 结论先说

1. **判据必须是窗口像素，而且必须是「有没有纹理」**。按这条把实验台做出来了
   （`tools/diag/`），并用它在本机跑出两个反直觉的事实：
   - **usbmmidd 虚拟显示器（`outputTechnology=5`）不会复现白窗**：作为唯一活动输出时，
     Flutter 模板 App 的首帧像素 `mean=238.9 / stddev≈16`，判据 `Content`。
   - **现有的拓扑自证判不了这台机器**：usbmmidd 报的是 `hdmi(5)`（不是 16/17），
     所以 `indirect_only=0`，NYCD-243 那条「只有间接显示器」的提示条**不会出现**。
2. **Windows 嵌入层没有任何「换渲染后端」的开关可用**（源码级确认，见 §3）：
   合成器由 `egl::Manager::Create()` 成不成功决定，不读 `--enable-software-rendering`；
   `FLUTTER_ENGINE_SWITCHES` 在 release 构建里被 `#ifndef FLUTTER_RELEASE` 编译掉了；
   `ANGLE_DEFAULT_PLATFORM` 被 Flutter 的 `EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE` 显式覆盖
   （实测塞非法值行为不变）。所以「自动切后端」只能是**重开引擎**，不能是「设个环境变量」。
3. **修法是四级阶梯 + 像素复验**（`native/common/include/nycdesk/common/render_fallback.hpp`
   + runner）：`default → 重建渲染表面 → 重启引擎(软件渲染) → GDI 兜底`，每一级都用像素再验
   一次，末端用 GDI 面板保证「任何拓扑下用户都能看到一句能带走的诊断」。
   真进程端到端实测（白帧实验台）：三级全部走完并落到 GDI 面板（§4/§5 有原文与截图）。
4. **未做到：本机没能复现「间接显示器（`outputTechnology=16`）下白窗」**。ToDesk 的
   `VDisplay00` 驱动已不在本机（`Get-PnpDevice -Class Display` 只剩 NVIDIA / AMD /
   usbmmidd），RDP 会话会踢掉控制台会话且没有第二台机可连。所以「阶梯在真·间接拓扑上
   能不能救回画面」仍未验证；能验证的那一半（判空→降级→复验→兜底）已用真进程跑通。

## 1. 实验台（可重复触发，不进产品）

`tools/diag/`（判据只有一份，三份脚本共用 `win32interop.ps1`；说明见 `tools/diag/README.md`）：

| 脚本 | 作用 |
| --- | --- |
| `display_topology.ps1` | 活动路径 / `outputTechnology` / `indirect_only` / SessionId / `SM_REMOTESESSION` / dwm，落 JSON |
| `window_pixel_probe.ps1` | 屏幕腿（`CopyFromScreen`，判据）+ `PrintWindow(PW_RENDERFULLCONTENT)` 腿（归因），输出 `mean/stddev/non_black/唯一色数` + PNG |
| `flutter_blank_bench.ps1` | 一次运行 = 一个拓扑 × 一组环境变量：起进程 → 等窗口 → 临时置顶 → 判像素 → 记窗口树/GPU/日志 → 收工 → 再记拓扑 |

判据（与产品同口径，`render_fallback.hpp:JudgeWindowFrame`）：`stddev < 1.5` → Blank；
`non_black ≤ 0.2%` → Blank；抓不到帧 → NoData；其余 → Content。

两个把判据做诚实的细节，都是踩出来的：

- **必须临时置顶再抓屏**。第一版只调 `SetForegroundWindow`，后台进程调不动前台，抓回来的是
  用户正在用的 IDE 窗口 —— 当时结论正好是反的。改用 `HWND_TOPMOST` + `DwmFlush`，抓完还原。
- **亮度门槛不能照抄视频帧那道 250**。窗口像素是 DIB 原样，浅色主题的空白窗落在
  `#FEF7FF`（luma≈250.0）：白帧实验台实测 `mean=249.96 / stddev=0.19`，用 `mean ≥ 250`
  会判成「有内容」，**整条降级阶梯一次都不触发**。改成「没有纹理就是空白」后当场变 Blank
  （已固化成单测，见 §5 的 RED-B）。

## 2. 三种拓扑的实验结果

本机现状（`session=1 remote=0 dwm=True`，控制台会话）：

| # | 拓扑（`QDC_ONLY_ACTIVE_PATHS`） | 被测 App | 屏幕腿像素 | 判据 | 说明 |
| --- | --- | --- | --- | --- | --- |
| a | 2 路：`internal(0x80000000)` 144Hz + `hdmi(5)` 60Hz，clone（同一 source `\\.\DISPLAY1`，1920×1080） | `flutter_min` 模板（debug） | `mean=245.5 stddev=16.28 non_black=1.0000` | **Content** | 对照：有直连输出 |
| b | 1 路：`hdmi(5)`（= usbmmidd `USB Mobile Monitor Virtual Display`），1024×768 | `flutter_min` 模板（debug） | 1028×681 客户区：`mean=240.15 stddev=39.16 non_black=0.9786` | **Content** | **未复现**：`DisplaySwitch /external` 后只剩虚拟输出，模板 App 照常出画 |
| c | RDP 会话 | — | — | **未跑** | 本机做回路 RDP 会踢掉控制台会话（用户正在用），且没有第二台机可连；见 §6 |

a→b 的切换命令与还原（**每一步前后都记了拓扑**，原文 `~/.capy/work/NYCD-262/evidence/switch.log`）：

```
[08:31:43] before: indirect_only=False active=2 indirect=0 direct=2 techs=internal+hdmi
[08:31:43] DisplaySwitch /external
[08:31:48] after /external: active=1 techs=hdmi indirect_only=False
（其间 b 组实验）
restore DisplaySwitch /clone
after restore: indirect_only=False active=2 techs=internal+hdmi
```

**为什么 b 没复现，而现场是白窗**：现场（NYCD-243 取证）唯一活动输出是 ToDesk 的
`VDisplay00`，`outputTechnology=16`（`INDIRECT_WIRED`，IddCx 间接显示）；usbmmidd 报的是
`5`（HDMI），走普通 WDDM 输出。两者在 DWM 里不是同一条呈现路径，所以「只有虚拟显示器」
这句话不足以复现 —— 真正的判别量是 `outputTechnology ∈ {16,17}`，而 **usbmmidd 恰好不在其中**。

## 3. 归因：三件事分开看（以及引擎日志里能区分它们的那一行）

| 假设 | 能区分它的证据 | 本机实测 |
| --- | --- | --- |
| ① ANGLE/D3D11 初始化失败 | 引擎 stderr 出现 `Failed to get a compatible EGLdisplay` / `Failed to initialize EGL via ANGLE` / `Surface creation failed.`（`shell/platform/windows/egl/manager.cc`）。出现这几行 → 嵌入层会**自动**退到 `CompositorSoftware`（`flutter_windows_engine.cc`：`egl_manager_ ? CompositorOpenGL : CompositorSoftware`） | **没有出现**：模板 App 与产品包都正常出画，stderr 只有 `persistent_cache` 的 INFO |
| ② DirectComposition 不合成 / ③ present 成功但 DWM 丢帧 | 产品自己打的 `render_health`（屏幕腿）与 `render_health_leg leg=printwindow`（窗口合成树）**两条腿**，外加引擎呈现计数（`FlutterCompositorPresentLayers` 的 B/E 成对说明 present 返回了）。两条腿不一致（`printwindow=Content`）→ 内容在 DWM 的窗口合成树里、只是没上屏（②）；两条都 Blank → 内容没进 DWM（③ 或 ② 的更深一层） | 本机无法区分：没有 16/17 输出，构造不出白窗 |

**必须如实说**：我拿不出「现场那一行引擎日志的原文」，因为这台机器上现在没有能让它出现的
拓扑（`VDisplay00` 已不存在）。2026-12-13 那一轮（NYCD-243）的取证是：
`GPURasterizer::Draw ×40`、`Rasterizer::DrawToSurfaces ×40`、
`FlutterCompositorPresentLayers ×40`（B/E 成对、单次 4µs~44ms）、
`ext.flutter.didSendFirstFrameRasterizedEvent=true`，同时窗口像素全白 —— 即**假设 ① 已被
排除、②/③ 未分**。本轮能做的是把「②/③ 的分辨」变成产品每次启动都自动留下的一行，
下次现场出现白窗时，那两行就是能区分的日志。

两个「顺手排除」的修法方向，本轮有实测证据：

- `ANGLE_DEFAULT_PLATFORM=swiftshader` 不可能作为降级手段：Flutter 在
  `egl/manager.cc:53-55` 显式请求 `EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE`，
  `ANGLE_DEFAULT_PLATFORM` 只在「未指定平台类型」时生效。**坏输入验证**：塞非法值
  `ANGLE_DEFAULT_PLATFORM=no-such-backend` 与 `=swiftshader` 各跑一次模板 App，像素**逐同**：
  `mean=245.481 / stddev=16.306`（非法值）对 `mean=245.483 / stddev=16.306`（swiftshader），
  判据都是 `Content` —— 说明这个环境变量在 Flutter 这条路径上根本没被读。
- `--enable-software-rendering` 不是「切到软件渲染」的开关：Windows 嵌入层的合成器只看
  `egl::Manager::Create()`；而 release 构建里 `FLUTTER_ENGINE_SWITCHES` 整个读取被
  `#ifndef FLUTTER_RELEASE` 编译掉（`shell/platform/common/engine_switches.cc`；本机
  `windows-x64-release/flutter_windows.dll` 里确实没有这个字符串，debug 版里有）。
  实测（debug、开关确实被读）：`FLUTTER_ENGINE_SWITCHES=2` + `verbose-logging` +
  `enable-software-rendering` 起的模板 App 照常出画，stderr 只有
  `[INFO:flutter/common/graphics/persistent_cache.cc] ...`，没有软件合成器的迹象。

## 4. 修法：四级阶梯 + 每次都用像素复验

`native/common/include/nycdesk/common/render_fallback.hpp`（纯逻辑，20 条单测）：

```text
kDefault ──blank/nodata──▶ kReinitSurface ──▶ kSoftwareRenderer ──▶ kGdiFallback
   ▲                              │                    │                  │
   └──── Content（停住，不降级）────┘                    └─ 仍空白 ─────────┘
```

- **kReinitSurface**：窗口客户区改 1px 再改回 → `FlutterWindowsView::ResizeRenderSurface`
  销毁并重建 EGL 表面/交换链。代价最小、不改引擎任何设置，先试它。
- **kSoftwareRenderer**：拆掉引擎重开一份（新的 EGL display/device/context + 新视图窗口），
  并设上 `FLUTTER_ENGINE_SWITCHES=1 / FLUTTER_ENGINE_SWITCH_1=enable-software-rendering`。
  前半（重开引擎）在任何构建里都有效；后半只在非 release 构建里被读 —— 结论以复验为准，
  所以「开关没生效」不会变成假绿。
- **kGdiFallback**：`render_fallback_panel.cpp` 用 GDI 画一块盖住客户区的面板：判定、拓扑、
  阶梯、怎么反馈，外加「重新检测渲染」按钮（`WM_COMMAND` → 从 default 重走自证，
  能出画就自动收回面板）。

自审又补了一条：**被别的窗口盖住的那一轮不是证据**。屏幕腿先做中心点归属检查
（`WindowFromPoint` / `IsChild` / `GA_ROOT`），没暴露就 `captured=false, error=ERROR_RETRY`，
runner 用 `ShouldSkipHealthRound` 跳过重试（最多 3 次）—— 否则一块置顶的白页浏览器会把我们
正常的界面判成空白，然后被 GDI 面板盖住（实验台第一版正好抓到用户的 IDE 窗口）。

runner 侧（`flutter_window.cpp`）：首帧自证由**定时器**起（不是只挂在首帧回调上 ——
首帧回调不来本身就是要处理的现场），1.5s 后抓两条腿像素，判据 `JudgeWindowFrame`，
判空就降级。启动可用 `NYCDESK_RENDERER=default|reinit_surface|software|gdi` 从某一级起步
（排障用；拼错退回 default，不让程序起不来）。

日志（一行一条，ASCII，便于 grep 与贴给支持）：

```
render_health stage=default verdict=Blank measured=1 mean=250.0 stddev=0.22 non_black=1.0000
render_health_leg leg=printwindow stage=default verdict=Blank measured=1 mean=250.0 stddev=0.00 non_black=1.0000
renderer_fallback reason=first_frame_not_presented from=default to=reinit_surface verdict=Blank measured=1 mean=250.0 stddev=0.22 non_black=1.0000
render_health surface_recreated size=1264x681
renderer_fallback backend_switch=software_rendering env_applied=1
renderer_fallback reason=first_frame_not_presented from=software to=gdi verdict=Blank measured=1 mean=250.0 stddev=0.18 non_black=1.0000
renderer_fallback panel=gdi visible=1
```

## 5. 先红后绿（原文）

单测：`tests/native/render_fallback_test.cpp`，20 条，ctest 套件 `render_fallback`。

**RED-A（旧实现 = 没有首帧自证、没有任何降级）**：把 `NextRendererStage` 改成
`return current`（即今天发布版的行为），重编后：

```
  FAIL .../render_fallback_test.cpp:177 CHECK 失败: nycdesk::NextRendererStage(kDefault, Blank) == kReinitSurface
  FAIL ...:179 CHECK 失败: nycdesk::NextRendererStage(kReinitSurface, Blank) == kSoftwareRenderer
  FAIL ...:181 CHECK 失败: nycdesk::NextRendererStage(kSoftwareRenderer, Blank) == kGdiFallback
[  FAILED  ] render_fallback_blank_first_frame_walks_the_ladder（3 处断言失败）
[  FAILED  ] render_fallback_first_frame_timeout_also_falls_back（1 处断言失败）
  FAIL ...:202 CHECK 失败: nycdesk::RendererStagePresentsUi(stage)
  FAIL ...:203 CHECK_EQ 失败: steps == 3，实际 10，期望 3
[  FAILED  ] render_fallback_software_failure_reaches_gdi（2 处断言失败）
用例 18 个，失败 3 个，断言失败 6 处
```

**RED-B（旧判据 = 视频帧那道 250 亮度门槛）**：

```
  FAIL ...:137 CHECK 失败: nycdesk::JudgeWindowFrame(sample) == Blank      ← #FEF7FF, mean=249.96
  FAIL ...:148 CHECK 失败: nycdesk::JudgeWindowFrame(sample) == Blank ×2   ← 中灰 / 240 灰
用例 18 个，失败 2 个，断言失败 3 处
```

**GREEN（改回本轮实现）**：

```
用例 20 个，失败 0 个，断言失败 0 处
ctest -R render_fallback → 1/1 Passed
```

**真进程端到端（白帧实验台）**：把产品的 `data/` 换成首帧纯白的 Flutter 包（`#FEF7FF`），
跑修好的 runner —— 三级全部触发并落到 GDI 面板，日志即 §4 那段原文；`PrintWindow` 腿抓到的
面板像素 `mean=58.8 stddev=79.55`（深底亮字），截图在
`~/.capy/work/NYCD-262/evidence/prod-gdi/probe-printwindow_full.png`（强制 GDI 档的图，正文有
「判定：窗口像素 Blank / 显示拓扑：活动输出 2 路… / 渲染阶段：default → reinit_surface →
software → gdi」与「重新检测渲染」按钮）。

**反向验证（不许误降级）**：同一个 runner 跑真实 UI（用隔离的 `LOCALAPPDATA`，避免与用户
正在跑的实例撞单实例锁 —— 撞上会 `exit(0)`，第一版就是这么误判成"崩溃"的）：

```
render_health stage=default verdict=Content measured=1 mean=212.9 stddev=75.49 non_black=1.0000
render_health_leg leg=printwindow stage=default verdict=Content measured=1 mean=212.9 stddev=75.49 non_black=1.0000
```

没有 `renderer_fallback`，窗口像素 `Content` —— 正常机器不会被打扰。

## 6. 没做到的 / 需要现场

- **真·间接拓扑（16/17）下的白窗本机复现不了**：ToDesk `VDisplay00` 已不在本机，RDP 会踢掉
  控制台会话且没有第二台机。所以「阶梯在那种拓扑下能否救回画面」仍未验证。
- 因此「根因唯一」还不能宣布：假设 ①（ANGLE 初始化失败）本轮已**排除**（无相关日志、
  同版本引擎在本机正常出画）；②（DComp 不合成）与 ③（present 成功但 DWM 丢帧）**仍未分开**。
  下一台能复现的机器上，只要看两行：`render_health`（屏幕腿）与
  `render_health_leg leg=printwindow`（窗口合成树）。不一致 = ②；两条都 Blank = ③。
- 「重新检测渲染」按钮这条交互没有在真机上点过（代码路径已通：`WM_COMMAND` → 重走自证）。
- 没有在物理内屏/直连输出下做「拔掉虚拟显示器」的复测（用户正在使用这台机，不做干扰）。

## 7. 门禁与验证（数字，都在本 worktree 实测）

下表是**第二次合并 main（`b68374632`，NYCD-252 B5 树）之后**的最终一轮；两次合并与合并前的轮次见 §7.1 / §7.2。

| 项 | 命令 | 结果 |
| --- | --- | --- |
| MinGW 全量构建 | `cmake --build --preset common-mingw-debug` | 0 告警（`-Werror` 下通过） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug --repeat until-pass:2` | **102/102 passed**（第二次合并后的收尾轮首跑全过；抖动逐轮留痕见 §7.4） |
| `render_fallback` 套件 | `ctest -R render_fallback` | 1/1 Passed；`nycdesk_tests --filter=render_fallback` **20/20** |
| MSVC 宿主/平台库 | `bash tools/build/build_win_media.sh` | PASS，零告警（`/W4 /WX`）；ctest **36/36** |
| MSVC runner | `flutter build windows --release` | 成功（runner 用 `/W4 /WX` 编；本轮合并解冲突后**先编译过一次、报到 C2664 并修掉**，见 §7.1） |
| 门禁 | `python tools/ci/runall.py` | **11 道全 PASS**（`dup` 见下） |
| `dup` 明细 | — | `tokens=25257/1696322`、`cap=25445`、`headroom=**+188（黄色，阈值 200）**、`blocks=10`、`ratio=0.014889`；基线已按流程重锚（`input_digest` `28ba104e6012`），`ratchet` 不再 stale |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **67/67 DETECTED -> OK** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 文件最新（schema_rev=30, messages=64, errors=42） |
| Python 工具 lint | `python -m ruff check tools/ci` | All checks passed |
| Flutter | `flutter analyze` / `flutter test -j 1` | `No issues found!`；**899 通过 / 2 跳过**（-j 1，11 分 34 秒；合并带进 main 的 Dart 改动后重跑） |
| Linux TLS 车道 | WSL Ubuntu 22.04（gcc 11.4）`native/linux_media/container/run-tls-ci.sh` | ctest **4/4**、必需用例 **6/6**、核对器自检 4/4、`TLS-LANE-OK` |

### 7.1 合并 main 之后

main 在 PR 打开后推进到 `545158bae`（批次2 整合 + 重锚 dup 基线），合并时**三处冲突**，逐一：

1. `apps/desktop_ui/windows/runner/flutter_window.cpp`：main 在 `SetChildContent` 之后也加了一次
   拓扑探针，与本分支启动时那一次重复。**只留一次**（本分支那次，它在 GDI 直取之前，且把结果存进
   成员给后续自证日志用），注释补上 main 的 NYCD-255 口径。
2. `display_topology_probe.cpp`：main 把提示条文案移进 `nycdesk/common`（NYCD-243/255），本分支把
   日志收给 `runner_log.h`。两边语义都留：取 main 的实现，日志走 `LogRunnerLine`。
3. `reports/stage-b-metrics.md`：生成的快照，先取 main 版，合并后重跑 `metrics.py` 再提交。

**这里的教训是「解完冲突必须跑编译器」这条规程又救了一次**：`flutter build windows --release` 报到
`flutter_window.cpp(72,30): error C2664`——main 把 `MaybeShow` 的第二个参数从 `DisplayTopology`
改成了 `DisplayTopologyProbe&`，我保留的那次调用还按旧签名传 `display_topology_.topology`。
`flutter analyze`、11 道门禁、MinGW/MSVC 宿主构建**全都不会碰到这行**（它是 Windows runner 的 C++），
只有 runner 构建会。修完后重建通过。

`dup` 余量从合并前的 +424 掉到 **+120（黄色，阈值 200）**：合并前 main 自己的余量就已经只有 189
（批次2 把余量吃掉了），本分支新增的代码只再吃掉约 69 token。`--json` 的 10 个重复块里没有一块来自
本分支（最重的是 android 的 `DebugGestureProbe.kt` 两份 123 token、`socket_linux/socket_win` 84+81、
`tls_openssl/tls_schannel` 69）。所以黄色如实记下，下一批开工前要先抽公共段再往上加——本轮没有
在本分支内能做掉的重复。

Flutter 测试数从 886 涨到 899 是因为合并带进了 main 的 Dart 用例（本分支未改 Dart，见 §5）。

### 7.1b 第二次合并 main（`b68374632`）

PR 绿了之后 main 又推进了一次（NYCD-252 B5），PR 变回 `dirty`，于是再合一次。**这次三处冲突全在
生成物/门禁快照上，代码侧零冲突**（`native/CMakeLists.txt` 自动合并）：

- `reports/stage-b-metrics.md` → 取 main 版后重跑 `metrics.py`；
- `tools/ci/dup_baseline.json` → 重跑 `dupcheck.py --update-baseline`（`dup=25257 cap=25445 headroom=188`）；
- `tools/ci/rules.lock.json` → 重签（`rules_guard --update-lock --why ...`，公式与阈值未动）。

合并后重跑：门禁 **11 道全 PASS**（`dup` 余量回到 **+188**，仍黄色）、MinGW 全量构建 0 告警、
MinGW ctest 见 §7.4、MSVC `build_win_media.sh` PASS 零告警 + ctest **36/36**。第二次合并没有
runner 改动，`flutter build` 与 Flutter 测试沿用第一次合并后的那轮。

### 7.2 合并前那一轮（留给复现）

- MinGW ctest **101/101 passed**（175s）；MSVC ctest **36/36**；`render_fallback` 20/20；
- 门禁 11 道全 PASS，`dup` `tokens=24900/1688294`、`cap=25324`、`headroom=+424`、`ratio=0.014749`
  （`input_digest` 7ad94db5f2a4；那个 head 的 `ratchet[stale]` 当时不报警）；
- 真进程端到端：产品 `data/` 换成首帧纯白包 → 日志依次
  `stage=default verdict=Blank` → `to=reinit_surface` → `surface_recreated` → `to=software`
  → `backend_switch=software_rendering env_applied=1` → `to=gdi` → `panel=gdi visible=1`；
  反向（真实 UI）只打 `stage=default verdict=Content`，无降级。
- 单测先红后绿：RED-A（`NextRendererStage` 恒返回当前值）3 用例/6 断言红、RED-B（旧的 250 亮度门槛）
  2 用例/3 断言红、GREEN 20/20。

### 7.4 MinGW 全量 ctest 的抖动（不是我引入的）

合并后连跑五轮全量 ctest（同一棵树、串行、无别的验证在跑），红过的用例四只、每一只单跑都过：

| 轮次 | 首跑结果 | 单跑复验 |
| --- | --- | --- |
| 第 1 轮 | 100/101，`session_release` 红 | 1/1 通过（4.08s） |
| 第 2 轮 | 99/101，`all_suites` + `host_audio` 红 | 各自 1/1 通过（82.09s、14.56s） |
| 第 3 轮 | 100/101，`host_audio` 红 | `host_audio` 三次单跑：过、红、过 |
| 第 4 轮（`--repeat until-pass:2`） | **101/101** | — |
| 第 5 轮（第二次合并后） | 101/102，`candidate_race` 红 | 1/1 通过（3.86s） |
| 第 6 轮（收尾） | **102/102** | — |

`host_audio` 的红是 `tests/native/host_audio_test.cpp:426 CHECK 失败: audio_after <= 1`（实测 2 包），
`reports/COL-252-ctest-retry.md` 与 `reports/COL-267.md` 已把它登记为「真实时间/节奏断言」的抖动，
根治是 COL-257（改成可控时钟或容差带），CI 侧用重试止血。本分支不碰音频链路，与它无关；
这里把四轮数字都写出来，是因为只报最后一轮的 101/101 就等于把抖动藏起来。

### 7.3 关于 CI 的 `linux-media-tls` 一红一绿

这个 head（`c0f9e5186`）上 `linux-media-tls` 先红、重跑后绿，最终 9/9 全绿。判定**与本改动无关**，证据三条：

1. 那条车道的入口是 `native/linux_media/container/run-tls-ci.sh`，它 `cmake -S native/linux_media`
   ——**独立工程**，既不读本分支改的 `native/CMakeLists.txt`，也不编译 `render_fallback.hpp` 或新单测；
2. 同一个 head 在本机 WSL 跑同一条车道：`TLS-LANE-OK`（4/4 + 6/6 + 自检 4/4）；
3. 同一个 head 上 `linux-media-transport`（另一条 Linux 车道，编的 common 文件更多）一直 success。

结论：apt/pip 那一层的抖动。**没有**用 `continue-on-error` 或跳过换绿——重跑是 GitHub 重跑整个 job。

## Outcome

- 判据与阶梯：`native/common/include/nycdesk/common/render_fallback.hpp`（`tests/native/render_fallback_test.cpp` **20 条单测**，套件名 `render_fallback`）。
- runner：`render_health_probe.{h,cpp}`（屏幕腿 + PrintWindow 腿取样）、
  `render_fallback_panel.{h,cpp}`（GDI 兜底面板 + 重试）、`runner_log.h`（唯一日志出口，
  顺手把 `display_topology_probe.cpp` 里那份重复的 LogLine 收进来）、
  `flutter_window.cpp`（定时器自证、四级降级、`NYCDESK_RENDERER` 覆盖）。
- 实验台：`tools/diag/{win32interop,display_topology,window_pixel_probe,flutter_blank_bench}.ps1`
  + `tools/diag/README.md`（不进产品）。
- 本机实测把「虚拟显示器 = 白窗」这个前提收窄为「`outputTechnology ∈ {16,17}`」，
  并证明现有 `indirect_only` 判据**不会**在这台机器上报警。

## PR

`colinqd/NYCDesk#50`（base `main`，head `fix/flutter-blank-window`）。head sha 见 PR；合并 main 之后的最终 head 在 PR 上，CI 结果也以那里为准。

## Needs

- 一台能复现白窗的机器（ToDesk `VDisplay00` 在位，或一个 RDP 会话），用来把 ②/③ 分开并验证
  阶梯在那种拓扑下是否救得回画面。**用户可以自己做的**：在这台机上装回 ToDesk 并连一次
  （或从另一台机 RDP 进来），然后把桌面壳的 stderr（`app-err.log`）发回来 —— 里面会有
  `render_health` 与 `render_health_leg` 两行。
- 若现场确认 ②（内容在 DWM 树里、只是没上屏），下一步可试「不做 SetChildContent、让
  FlutterView 自己当顶层窗口」这条结构性改法；本轮没有可复现环境，**不能**拿它当修法交付。

## Cost

约 1 小时 50 分（Win32/Flutter 源码比对、两轮 MinGW 构建、五轮 runner 构建、实验台四版返工、
真进程白帧端到端、单测红绿各两轮、门禁）。没有额外付费资源。

## Lesson

**判据的阈值是有适用域的，照抄会把「没测到」伪装成「没问题」。** 同一块白窗，视频帧判据
（250 亮度门槛）说 Content、窗口像素判据说 Blank；如果没在实验台上先撞到这一下，本轮交出去的
就是一条永远不触发的降级阶梯 —— 而它在代码评审、单测（若按视频帧语义写）和真机正常路径上
都会是绿的。窗口像素与视频帧的差别（有没有 YUV 往返、有没有编码噪声）必须体现在阈值里，
不能只体现在注释里。
