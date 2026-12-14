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

| 项 | 命令 | 结果 |
| --- | --- | --- |
| MinGW 全量构建 | `cmake --build --preset common-mingw-debug` | 0 告警（`-Werror` 下通过，269+62 个目标） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug` | **101/101 passed**（175s） |
| `render_fallback` 套件 | `ctest -R render_fallback` | 1/1 Passed；`nycdesk_tests --filter=render_fallback` **20/20** |
| MSVC 宿主/平台库 | `bash tools/build/build_win_media.sh` | PASS，零告警（`/W4 /WX`） |
| MSVC runner | `flutter build windows --release` | 成功（runner 用 `/W4 /WX` 编，含本轮新增的 5 个源文件） |
| 门禁 | `python tools/ci/runall.py` | **11 道全 PASS**（`dup` 见下） |
| `dup` 明细 | — | `tokens=24900/1688294`、`cap=25324`、`headroom=**+424**`、`blocks=10`、`ratio=0.014749`；`ratchet[stale]`（`input_digest` 3113b888bbf2 → 7ad94db5f2a4，代码变了，本轮不报警） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **67/67 DETECTED -> OK** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 文件最新（schema_rev=30, messages=64, errors=42） |
| Python 工具 lint | `python -m ruff check tools/ci` | All checks passed |
| Flutter | `flutter analyze` / `flutter test -j 1` | 见 PR 的 CI（本机只跑了 analyze；Dart 侧本轮未改动） |

## Outcome

- 判据与阶梯：`native/common/include/nycdesk/common/render_fallback.hpp`（18 条单测）。
- runner：`render_health_probe.{h,cpp}`（屏幕腿 + PrintWindow 腿取样）、
  `render_fallback_panel.{h,cpp}`（GDI 兜底面板 + 重试）、`runner_log.h`（唯一日志出口，
  顺手把 `display_topology_probe.cpp` 里那份重复的 LogLine 收进来）、
  `flutter_window.cpp`（定时器自证、四级降级、`NYCDESK_RENDERER` 覆盖）。
- 实验台：`tools/diag/{win32interop,display_topology,window_pixel_probe,flutter_blank_bench}.ps1`
  + `tools/diag/README.md`（不进产品）。
- 本机实测把「虚拟显示器 = 白窗」这个前提收窄为「`outputTechnology ∈ {16,17}`」，
  并证明现有 `indirect_only` 判据**不会**在这台机器上报警。

## PR

`colinqd/NYCDesk#<号>`（base `main`，head `fix/flutter-blank-window`，head sha 见 PR）。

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
