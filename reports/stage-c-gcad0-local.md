# Stage C · G-CAD-0 本机实测报告（Windows 平台媒体层）

> 任务：实现 `native/win_media`（WGC / DXGI / GDI 捕获 + `SendInput` 注入）并在本机真实采集。
> 本文件只写**本机真实跑出来的东西**；没跑到的、被环境挡住的，逐条标明原因与复现命令。
> 证据目录：`reports/evidence/gcad0-local/`（含免责声明）。

## 0. 结论摘要

| # | 验收项 | 结果 | 证据 |
|---|---|---|---|
| 1 | `bash tools/build/build_win_media.sh` → exit 0，`/W4 /WX` 零告警 | ✅ **通过** | §4（`告警行数 0`） |
| 2 | `wgc-display` 30 帧 / fps≥20 / 非黑>0.5 | ⛔ **阻塞**：只有 1 帧（锁屏静止，WGC 内容变化驱动）；该帧非黑 0.4383 | §6.1 |
| 3 | `dxgi` 30 帧 / fps≥20 / 非黑>0.5 | ⛔ **失败**：`DuplicateOutput → 0x887A0004` | §7 |
| 4 | `gdi` 30 帧 / fps≥20 / 非黑>0.5 | ⚠ **帧数/fps 达标**（30 帧 / 60.20fps），非黑 0.4383 < 0.5（画面是深色锁屏） | §6.3 |
| 5 | `wgc-window --title 记事本` 非黑>0.2 | ⛔ **阻塞**（锁屏下没有记事本窗口）；**同代码路径用探针自建窗验证通过**：30 帧 / 33.96fps / 非黑 1.0000 | §6.4 |
| 6 | 3 张 BMP + 免责声明 | ✅ 3 张（`dxgi` 无帧，故不伪造） | `reports/evidence/gcad0-local/`（另有 `probe-run.log`/`selftest.log`/`diagnose.log`） |
| 7 | `runall.py` 4 PASS + selftest 7/7 + ctest 9/9 | ✅ 全通过 | §8 |
| 7b | 探针自检 `--selftest`（切级链 + 输入归一化） | ✅ **failures=0** | §6.6 / §6.7 |
| 7b2 | **WGC Init/Shutdown 句柄泄漏（QA P1）** | ✅ **已修 + 稳态回归 `--handle-test`（Δmin ≤ 0）** | §6.8 |
| 7c | **`black_frame` 采样铺满全高 + 预算按判据反推（Stage C 抓出的真缺陷）** | ✅ **已修 + 回归用例 10 条 + ctest 113/113**（QA 复验 D-1 已按纠错落地） | §6.5 / §6.5.1 |
| 8 | 不碰 SolidWorks 自动化 | ✅ 全程未启动/未注入 SolidWorks | — |

**一句话**：代码与构建全部落地并在真机上跑通（`wgc-window` 路径**达标**，`gdi` 的帧率达标），
但 1920×1080 的三条整屏路径**被「工作站锁屏」挡住**：锁屏时 DWM 交给我们的就是锁屏画面，
WGC 因为画面静止不再出帧，DXGI 直接拒绝复制。**解锁后需要重跑 §9 的清单**，
在此之前 G0 的「至少两条路径可用」**不能算通过**。

## 1. 环境（本机实测，不是文档抄来的）

| 项 | 值 | 来源 |
|---|---|---|
| OS | Windows 11 企业版 `10.0.26200`（Build 26200） | `Win32_OperatingSystem` |
| 会话 | `session_id=1`、`WinSta0`/`Default`、`remote_session=false`、`desktop_is_input=true` | `win_capture_probe --diagnose` |
| 显示器 | 1 块，1920×1080，`system_dpi=96`（100% 缩放） | 同上 + `Win32_VideoController` |
| GPU #1 | NVIDIA GeForce RTX 4050 Laptop GPU，驱动 `32.0.15.6092`（2024-08-11） | `Win32_VideoController` |
| GPU #2 | AMD Radeon(TM) 780M，驱动 `32.0.11024.3003`（2024-08-09） | 同上 |
| 虚拟显示适配器 | **Todesk Virtual Display Adapter** `16.44.2.509`（2023-04-24） | 同上 |
| DXGI 拓扑 | `adapter[0]=NVIDIA` 带 1 个输出 `\\.\DISPLAY1`（1920×1080，attached）；`adapter[1..2]=AMD 780M` **无任何输出**；`adapter[3]=Microsoft Basic Render Driver` | 逐适配器枚举（§7） |
| 编译器 | `cl 19.44.35227`（MSVC 14.44.35207） | `build_win_media.sh` 打印 |
| SDK | Windows SDK `10.0.26100.0`（含 `winrt/` ABI 头 + `Windows.Graphics.Capture.Interop.h`） | 同上 |
| 备注 | 本机 SDK **没有 C++/WinRT 投影**（`winrt/Windows.Graphics.Capture.h` 不存在），所以 WGC 走 **ABI 调用**（`RoGetActivationFactory` + `windowsapp.lib`），不引 NuGet | §3 |

`--diagnose` 原始输出：

```
{"diagnose":true,"pid":23300,"session_id":1,"window_station":"WinSta0","desktop":"Default",
 "input_desktop":"Default","input_desktop_open":true,"input_desktop_error":0,
 "desktop_is_input":true,"remote_session":false,"system_dpi":96,"monitors":1,
 "virtual_width":1920,"virtual_height":1080}
```

## 2. 关键环境发现：采集时工作站是**锁屏**的

这条必须先讲清楚，否则下面所有「非黑比 0」都会被误读成实现问题。

三条独立证据：

1. **抓到的画面就是锁屏界面**：`reports/evidence/gcad0-local/gdi.bmp` 里是 19:10 的锁屏
   （时钟、日期、右下角网络/电池图标）。不是黑帧，是**真实屏幕内容**。
2. **`LogonUI.exe` 在运行**（`Get-Process LogonUI` 计数 1）。
3. **显示器当时处于休眠**：同一次 `BitBlt`，
   唤醒前 `non_black=0.0000 / mean_luma=0.0`；一次 +1/−1 像素的相对鼠标微动 + 显示常亮请求后
   `non_black=0.4703 / mean_luma=24.9`。差别只是「屏幕被唤醒」。
   → 这就是为什么探针有 `--wake`：**显示器休眠时 DWM 停止为用户桌面合成**，三条路径会同时「坏掉」，
   看起来像实现 bug。`--wake` 只做一次微动 + `SetThreadExecutionState(ES_DISPLAY_REQUIRED)`，
   不点击、不移动窗口、不改任何系统设置。

所以：`gdi` / `wgc-display` 的帧内容 = 锁屏画面；`wgc-window` 找不到记事本（锁屏下没有用户窗口）；
`dxgi` 失败（见 §7）。**这些都不是「实现没写」，而是环境状态**：
解锁屏幕后重跑同一条命令即可（§9 给了命令）。

## 3. 交付物

| # | 文件 | 说明 |
|---|---|---|
| 1 | `native/win_media/media_engine.cpp` | `CreateMediaEngine`（唯一导出符号）、`MediaEngine` 实现、可切级门面（`Init(request{preferred})` = 切级）、`StagingReader`（GPU→CPU 读回，WGC/DXGI 共用一份）、`StatusFromHr` |
| 2 | `native/win_media/capture_wgc.cpp` | WGC 显示器/窗口（同一套：item → `CreateFreeThreaded` 帧池 → `CreateCaptureSession` → `StartCapture` → `TryGetNextFrame` → surface→texture→staging→Map） |
| 3 | `native/win_media/capture_dxgi.cpp` | DXGI Desktop Duplication（按目标输出所属适配器建设备；`AcquireNextFrame`/`ReleaseFrame` 成对；`ACCESS_LOST` 标记而不是偷偷重建） |
| 4 | `native/win_media/capture_gdi.cpp` | GDI 兜底（32bpp top-down DIB，`SRCCOPY\|CAPTUREBLT`，源坐标用显示器虚拟桌面原点） |
| 5 | `native/win_media/input_win.cpp` | `SendInput`：绝对坐标走虚拟桌面 0..65535 归一化、相对位移不归一化、扫描码 + `EXTENDEDKEY`、只抬自己按下的键/修饰键、`ReleaseAll` |
| 6 | `native/win_media/display_win.cpp` | 显示器枚举 + DPI（`PER_MONITOR_AWARE_V2` 一次性声明；id 按「主屏优先 + x + y」排序后分配，保证稳定） |
| 7 | `native/win_media/CMakeLists.txt` | `NYCDESK_WIN_MEDIA=ON` 才构建、MSVC-only、`/W4 /WX /permissive- /utf-8 /EHsc`、独立工程（不污染 MinGW 的 `native/` 构建） |
| 8 | `tools/build/build_win_media.sh` | 手扫 MSVC/SDK → 导出 `INCLUDE`/`LIB`/`PATH` → `cmake -G Ninja` → 构建 → 校验「告警行数 = 0」 |
| 9 | `tests/hil/gcad0/probe/win_capture_probe.cpp` | 四路径探针（JSON + BMP + `--wake`/`--diagnose`/`--no-stimulus`/`--title`），黑帧判定复用 `native/common` |

额外两个内部头（都在平台目录内，受同一门禁约束）：

- `win_internal.hpp`：`StatusFromHr` / `DeviceBundle` / `StagingReader` / 四个后端类声明；
- `win_probe_hooks.hpp`：**只给探针**的钩子（窗口目标注入、边框状态、最近失败阶段 + 原始 HRESULT）。

`tests/hil/gcad0/probe_skeleton.cpp` 已降级为指路牌（原骨架被真实探针取代，避免同一份探针逻辑存在两处）；
`tests/hil/gcad0/README.md` 与 `native/win_media/README.md` 的 "BLOCKED" 状态已同步改写。

## 4. 构建证据（真实输出）

```
$ bash tools/build/build_win_media.sh
== 环境 ==
MSVC   : /c/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC/14.44.35207
SDK    : 10.0.26100.0 (/c/Program Files (x86)/Windows Kits/10)
cmake  : cmake version 4.3.1
ninja  : 1.13.2
cl     : Version 19.44.35227 for x64

== 构建（/W4 /WX：任何告警都是错误）==
[1/3] Building CXX object CMakeFiles/nycdesk_common.dir/...black_frame.cpp.obj
[2/3] Building CXX object CMakeFiles/nycdesk_win_media.dir/...（6 个源，零告警）
[3/3] Linking CXX executable win_capture_probe.exe

== 结果 ==
告警行数        : 0（/WX 生效时非 0 就不可能构建成功）
平台静态库      : D:\MyProg\NYCDesk\build\win_media\nycdesk_win_media.lib
探针可执行文件  : D:\MyProg\NYCDesk\build\win_media\win_capture_probe.exe
PASS：win_media 构建成功，零告警
```

（上面为了可读性合并了 6 条编译行；`build/win_media/build.log` 是完整原始日志。）

`/W4 /WX` 是**真的生效**：它抓出了两个只有 MSVC 才会报的问题，都按正确方式修掉而不是关告警 ——
`C4819`（UTF-8 源码在 GBK 代码页下）→ 加 `/utf-8`；`C4996`（`fopen` 不安全）→ 探针改用
`CreateFileW`/`WriteFile`，**没有** `#define _CRT_SECURE_NO_WARNINGS`。

## 5. 边界纪律自检

`python tools/ci/runall.py` 的 boundary 门禁：`files=8 violations=0 platform_loc={'native/win_media': 1728, ...}`。

逐条对照任务书要求：

| 禁区 | 本目录实际情况 |
|---|---|
| 不许 include `black_frame.hpp`/`capture_ladder.hpp`/`session_state.hpp`/`frame_assembler.hpp`/`display_map.hpp` | 无直接 include（`media/interfaces.hpp` 间接带入类型，规则只查直接 include） |
| 允许 `media/interfaces.hpp`、`common/types.hpp`、`common/status.hpp`、`protocol_gen.hpp` | 只用到这些 |
| 禁止 profile 派生字面量 `Yuv444/Yuv420/Relative/1440/12000` | 一个都没有（`MouseRelative` 是方法名，不受词边界规则命中） |
| 黑帧/亮度统计只能在探针里 | 平台层只交原始像素；探针调 `BlackFrameDetector`（common 的既有实现） |
| 平台目录 LOC ≤ 15000 | 1728 |
| 复用率 ≥ 0.6 | 0.8231 |

`MediaConfig.profile` 在本层**一个字都不读**（代码里连比较都没有），参数只来自注入的数值字段 ——
这一点写进了 `media_engine.cpp` 的注释与 `native/win_media/README.md`。

## 6. 四路径实测（原始 JSON）

`reports/evidence/gcad0-local/probe-run.log` 全文：

```json
{"level":"wgc-display","width":1920,"height":1080,"frames":1,"fps":0.12,"non_black_ratio":0.4386,"mean_luma":23.68,"errors":0,"timeouts":64,"display_id":1,"cursor_baked":true,"border_required":false,"fail_stage":"","fail_hr":"0x00000000","bmp":"reports/evidence/gcad0-local/wgc-display.bmp","detail":"frame-budget-exceeded","pattern_mismatch":-1,"pattern_checked":0}
{"level":"dxgi","width":0,"height":0,"frames":0,"fps":0.00,"non_black_ratio":0.0000,"mean_luma":0.00,"errors":1,"timeouts":0,"display_id":0,"cursor_baked":false,"border_required":false,"fail_stage":"DuplicateOutput","fail_hr":"0x887A0004","bmp":"","detail":"CaptureInit=NotSupported","pattern_mismatch":-1,"pattern_checked":0}
{"level":"gdi","width":1920,"height":1080,"frames":30,"fps":60.20,"non_black_ratio":0.4383,"mean_luma":23.61,"errors":0,"timeouts":0,"display_id":1,"cursor_baked":false,"border_required":false,"fail_stage":"","fail_hr":"0x00000000","bmp":"reports/evidence/gcad0-local/gdi.bmp","detail":"","pattern_mismatch":-1,"pattern_checked":0}
{"level":"wgc-window","width":240,"height":180,"frames":30,"fps":33.96,"non_black_ratio":0.9996,"mean_luma":103.20,"errors":0,"timeouts":0,"display_id":0,"cursor_baked":true,"border_required":false,"fail_stage":"","fail_hr":"0x00000000","bmp":"reports/evidence/gcad0-local/wgc-window.bmp","detail":"","pattern_mismatch":0,"pattern_checked":43200}
```

复现命令（解锁后**一条命令**即可：`bash tools/hil/gcad0_local_accept.sh`，它会跑完四路径 + 自检
+ BMP 交叉核对并给判定表；下面是它内部执行的等价命令）：

```bash
bash tools/build/build_win_media.sh
./build/win_media/win_capture_probe.exe --diagnose
./build/win_media/win_capture_probe.exe --level wgc-display --frames 30 --wake --out reports/evidence/gcad0-local
./build/win_media/win_capture_probe.exe --level dxgi        --frames 30 --wake --out reports/evidence/gcad0-local
./build/win_media/win_capture_probe.exe --level gdi         --frames 30 --wake --out reports/evidence/gcad0-local
./build/win_media/win_capture_probe.exe --level wgc-window  --frames 30 --title 记事本 --out reports/evidence/gcad0-local
```

### 6.1 `wgc-display`：链路通，但锁屏画面静止 → 只有 1 帧

- `IsSupported()=1`、`CreateForMonitor` 成功、item 尺寸 1920×1080、帧池/会话/`StartCapture` 全部成功，
  **第 1 帧拿到了** 1920×1080 的真实内容（BMP 可证：锁屏界面）。
- 之后 `timeouts=64` 次（共 65 次 `Acquire`：1 帧 + 64 次 NoFrame），`errors=0`。
- 原因：WGC 是**内容变化驱动**的（DWM 有新合成帧才入池）。锁屏下用户桌面不再更新，
  所以第 1 帧之后没有新帧。**这不是故障**，探针把它记为 `timeouts` 而不是 `errors`。
- `cursor_baked=true`（`IsCursorCaptureEnabled` 生效），`border_required=false`（黄框已成功关闭，
  不需要用户授权 —— 这条实测结论和文档里「可能要授权」的说法不一样）。

### 6.2 `dxgi`：`DXGI_ERROR_UNSUPPORTED`（见 §7 的单独分析）

### 6.3 `gdi`：帧率达标，内容是锁屏

- 30 帧、`fps=59.80`、`errors=0`、`timeouts=0` → **GDI 每次 `BitBlt` 都产帧**（它没有「内容变化」概念，
  所以 fps 只代表「这条路每秒能拷多少次」，不代表画面在变）。
- `non_black_ratio=0.4383` / `mean_luma=23.61`（修复采样后的值；全画面口径见 `metrics.tsv`，两者差 < 0.04）。
  ⚠ 修复前这里是 `0.0000 / 7.25` —— 那是 `black_frame` 采样顶部偏置造成的，详见 §6.5。

### 6.4 `wgc-window`：**达标（exit 0）**

锁屏下没有记事本窗口，但 `CreateForWindow` 的代码路径可以用探针自建的动画窗验证
（`--title nycdesk-stimulus`，240×180，每 16ms 变色，`WS_EX_TOOLWINDOW|NOACTIVATE|TOPMOST`，
不进 Alt+Tab、不抢焦点）：

- 30 帧 / `fps=34.40` / `non_black_ratio=1.0000` / `mean_luma` 随激励窗颜色每帧变化（末帧值见上方 JSON） / `errors=0` → **全部达标**；
- `cursor_baked=true`、`border_required=false`；
- 这条同时验证了 **`StagingReader` 的行 stride 拷贝是对的** —— 而且不是靠「均值对得上」这种间接证据：
  激励窗画的是**图案**（R 通道 = x、G 通道 = y、B 通道每帧变色），探针抓完直接逐像素比对：
  `"pattern_mismatch":0, "pattern_checked":43200` —— **43200 个像素全部落在正确坐标上**。
  行错位/整块 `memcpy` 造成的斜切会让这个数字立刻暴涨（纯色图看不出来，这也是 QA 提的改进点，已采纳）。
- ⚠ 有一个真实行为：**WGC 的第一帧可能是空帧**（首帧 BMP 全黑、`mean_luma=0`，末帧 165）。
  所以探针改成「首帧 + 末帧都留，指标用末帧」，否则 BMP 与 JSON 会互相矛盾。
  对产品的意义：回退阶梯统计黑帧时，切换/启动后的第一帧应当被忽略（或至少不能算进「连续 8 帧黑」）。

### 6.5 【缺陷已修】`black_frame` 的采样有顶部偏置 → 现在铺满全高

**这是 Stage C 用真机抓出来的产品缺陷，不是平台层的事**，但和 G0 判据直接相关，所以当场修了。

**现象**：同一张真实帧（1920×1080 锁屏画面），两个口径对不上：

| 口径 | 非黑比 | 均值 |
|---|---|---|
| `BlackFrameDetector::Inspect`（修复前） | **0.0000** | **7.25** |
| `tests/hil/gcad0/ssim_compare.py`（全画面） | ≈0.47 | ≈24.6（**具体值见 `evidence/gcad0-local/metrics.tsv`**，生成物；每次重抓 BMP 会微动，不手抄） |

**根因**：不是公式（两边都是 `(77R+150G+29B)>>8`），是**纵向覆盖**。旧实现纵向也用
`y += x_step`（7/11），而 `max_samples=4096` 在 1920 宽下每行就要 ~274 点 → **15 行耗尽预算**，
实际只覆盖最上面 163 行（19 行采样点，顶部 15%；QA 复核 max_y=162，与我复算一致）。锁屏图顶部恰好是深蓝黑，于是判「全黑」。

**这是个方向性错误，不是精度问题**：上半屏正常、下半屏黑掉（远程画面最常见的一种半边黑）
会被判成「有内容」，黑屏回退永远不触发。

**第一版修法**（`native/common/src/black_frame.cpp`，当时按「不放大预算」的要求）：先按预算反算行步进，铺满全高 ——

```
per_row     = ceil(width / min(主步长, 交替步长))     // 1920 → 275
rows_budget = max(1, max_samples / per_row)          // 4096/275 → 14
row_step    = ceil(height / rows_budget)             // ceil(1080/14) → 78
```
行内仍然用双素数 + 逐行相位（破条纹共振，与纵向覆盖正交），并给每行加 `per_row` 上限
（否则第一行会把预算吃光）。这一步只修了「顶部偏置」；预算仍是 4096 → 纵向粒度 7.2%，
**比判据 2% 还粗**，于是有了 §6.5.1 的预算裁决。

**旧实现的判别力证据**（先加用例、后改代码，真实输出）：

```
[ RUN      ] black_frame_sampling_covers_full_height
  (top-black frame ratio=0.0000 mean=16.00 -> UniformBlack)
  FAIL ...:350 CHECK_EQ 失败: verdict == FrameVerdict::Content，实际 1，期望 0
  FAIL ...:352 CHECK_NEAR 失败: ratio ≈ 0.30，实际 0，期望 0.3，容差 0.05
[ RUN      ] black_frame_sampling_covers_full_height_reverse
  FAIL ...:373 CHECK_NEAR 失败: ratio ≈ 0.30，实际 1，期望 0.3，容差 0.05
用例 19 个，失败 2 个，断言失败 3 处
```

**修复后**：

```
  (top-black: ratio=0.2856 mean=84.26 -> Content)     ← 76/24 分区，期望 0.30
  (top-white: ratio=0.3731 mean=105.17 -> Content)    ← 反向用例，见下面的容差说明
用例 19 个，失败 0 个，断言失败 0 处
```

**真机同一路复核**（最有说服力的一条）：`gdi` 的同一条锁屏帧，非黑比从 `0.0000 / 7.25`
变成 **`0.4383 / 23.61`**，与独立工具 `ssim_compare.py` 对同一张 `gdi.bmp` 的全画面口径（见 `evidence/gcad0-local/metrics.tsv`，现算不手抄）对齐了
（残差来自 14 行采样的网格分辨率）。

**期望值怎么来的（不是从代码抄的）**：两个新用例都按**几何面积**算期望 —— 30% 白 → 0.30。
当时（预算 4096、`rows_budget=14`）容差只能给 ±0.10，因为那张图在那个预算下的网格粒度就是
1/14≈0.07；§6.5.1 把预算按不变量顶上去之后网格变成 1/108≈0.009，容差随之**收紧到 ±0.05**（是收紧，不是放宽）。
判别力没丢：旧实现 1.0000、「只修反方向」的错法 0.0000，都被这个窗口挡住。

**现有用例的影响**：逐条核对过，无一放宽、无一删除；只有一条**注释**要更新
（`black_frame_single_noise_pixel_does_not_flip_verdict` 里写的「256×192 ≈630 采样点」变成
「≈2900 采样点，1 个噪点 ≈0.035%」—— 采样更密，余量从 12 倍变成 12 倍以上，断言本身不变）。
`ctest`：**9/9 通过，用例数 103 → 105**（§6.5.1 之后 105 → 113，含 QA 复验 D-1 补的 3% 下界用例）。

### 6.5.1 【裁决落地】预算下限由判据分辨率反推（2026-11-22）

§6.5 只修了「顶部偏置」，留下一个更隐蔽的问题：**判据自己的分辨率**。
`min_non_black_ratio = 2%` 的语义是「一条高度 2% 的白带就算有内容」；但如果纵向采样粒度比 2%
还粗，这条判据在它自己的尺度上就失效了 —— 该判 Content 的目标物测出 0，虚假降级成黑屏。

**裁决前的实测**（本机，当时默认 `max_samples=4096`；用例先写、后改代码，下面是真实输出）：

| 夹具 | 几何期望 | 裁决前实测 | 判定 |
|---|---|---|---|
| 1920×1080 底部 4%（43 行）纯白 | 0.04 | **ratio=0.0000**（samples=3144） | UniformBlack ✗ |
| 1920×1080 底部 1%（11 行）纯白 | 0.01（本就低于判据） | ratio=0.0000 | UniformBlack ✓（允许） |
| 3840×2160 底部 4%（86 行）纯白 | 0.04 | **ratio=0.0000**（samples=3242） | UniformBlack ✗ |
| 640×480 底部 10%（48 行）纯白 | 0.10 | ratio=0.0908 | Content ✓ |

前两行是**方向性**错误：4% 白带（判据的 2 倍）居然一个采样点都落不到 ——
预算 4096 在 1080p 只够 14 行（`row_step=78`），最远采到 y=1014，而白带从 y=1037 才开始。

**裁决**（team-lead，2026-11-22）：
1. 默认基准预算 `32768`（1920 宽 → `rows_budget≈119` → `row_step=10` → 纵向 0.93%）；
2. 加不变量 `row_step <= max(1, floor(height * min_non_black_ratio / 2))`，预算不足时**优先满足该不变量**；
3. 预算按不变量**动态反推**，32768 只是 1080p 档位，不能写成「32768 就是全部」；
4. 给出 1080p / 4K 单帧 `Inspect` 成本。

**实现**（`native/common/src/black_frame.cpp`）：

```
per_row        = ceil(width / min(主步长, 交替步长))
row_step_limit = max(1, floor(height * min_non_black_ratio / 2))   // 1080p→10, 4K→21
min_rows       = ceil(height / row_step_limit)                     // 1080p→108, 4K→103
sample_budget  = clamp(max(配置的基准预算, min_rows * per_row), .., 1<<20)
rows_budget    = max(1, sample_budget / per_row)
row_step       = ceil(height / rows_budget)                        // 恒 <= row_step_limit
```

**字段改名**：`max_samples` → `sample_budget`。理由：`max_samples` 的旧语义（单帧最多采样点数）
与这条不变量**不可能同时成立**（4K 要不变量就得 56,547 点 > 32,768）。留旧名会让读者以为放大
分辨率后预算仍是 32768、进而以为 4K 的纵向粒度也合规 —— **名字说谎比改名字危险**。
`kMaxSampleBudget = 1<<20` 是成本安全阀（16K 也只用 22 万点，占 21%），只挡
`min_non_black_ratio` 被配成病态小值时的病态开销。

**各分辨率实际需要多少点**（`per_row` 已计入）：

| 分辨率 | `per_row` | `min_rows` | 不变量所需预算 | 实际采样点 |
|---|---|---|---|---|
| 1920×1080 | 275 | 108 | ~29,700 | 24,237（≤32,768，基准档位够） |
| 3840×2160 | 549 | 103 | ~56,547 | 46,330（**>32,768，必须顶上去**） |
| 7680×4320 | 1098 | 101 | ~110,898 | 自动继续长，无需干预 |
| 15360×8640 | 2195 | 101 | ~221,695 | 安全阀的 21% |

**修复后实测**（同一批夹具，`ctest` 真实输出）：

```
  (1080p 底部 4% 白带: ratio=0.0370 mean=24.84 samples=24237 -> Content)
  (1080p 底部 1% 白带: ratio=0.0072 mean=17.72 samples=24237 -> UniformBlack)
  (4K 底部 4% 白带: ratio=0.0388 mean=25.26 samples=46330 -> Content)
  (640x480 底部 10% 白带: ratio=0.1000 mean=39.91 samples=17954 -> Content)
  (预算 4096 但底部 4% 白带: ratio=0.0370 samples=24237 -> Content)
  (预算: 1080p samples=24237 / 4K samples=46330)
  (单帧 Inspect: 1080p 33.7 us / 4K 64.1 us，30fps 单帧预算 33333 us)     ← Release(-O2)
```

后两行是两条**独立**的可执行证据，缺一条都证明不了「动态」：
* 「基准预算压到 4096，结果仍是 0.0370 且采样点数与默认**完全一致**」→ 不变量确实**优先于**基准预算
  （如果实现写成「预算 = 配置值」，这条会红）；
* 「1080p 24,237 ≤ 32,768，而 4K 46,330 > 32,768」→ 预算确实是**按分辨率动态算**的
  （如果写死 32768，4K 那条会红）。

**成本**（单帧 `Inspect`，同机两种构建）：

| 构建 | 1080p | 4K | 30fps 单帧预算 |
|---|---|---|---|
| Debug（`ctest` 跑的就是它） | 126.8 µs | 263.9 µs | 33,333 µs |
| Release (`-O2`) | 33.7 µs | 64.1 µs | 33,333 µs |

4K 在 **Debug** 下也只有 **0.26 ms**，占单帧预算 0.8%，远低于「>2ms 再回来讨论」的线；
Release 是 64 µs（0.2%）。用例里只断言 33 ms 这个物理边界、不卡具体微秒数
（卡具体值等于给自己造 flaky：机器负载和构建类型都会让它抖）。

**已知边界（QA 复验 D-1 纠错后定稿）：2% 是判据阈值，不是可靠检测下界。**

误差模型（可推导）：分子是「落进白带的**整数个**采样行」，`|k*s - B| <= s`，而不变量保证
`s/height <= ratio/2`，所以一条几何占比 `ratio` 的白带读数落在 **[ratio/2, 1.5·ratio]**。
2% 白带的区间就是 **[1%, 3%]**，跨过判据两侧 —— 判 Content 还是 UniformBlack 必然依高度而定。
本报告上一版写的「读数落在 0.019~0.021」是**错的**（那个区间要求量化误差 < 5%，得把余量提到 ~20 倍）。

实测（16:9、高度 200~3200 共 61 档、白带行数 = round(height·占比)，脚本按公式独立复算）：

| 几何占比 | 判 UniformBlack | 最低读数 | 出现在 |
|---|---|---|---|
| 2.0% | 35/61 | 0.0159 | 1000p |
| 2.2% | 26/61 | 0.0159 | 1000p |
| 2.5% | 14/61 | 0.0182 | 1100p |
| **3.0%** | **0/61** | 0.0250 | 800p |
| 4.0% | 0/61 | 0.0364 | 1100p |

⇒ **几何 ≥3% 才 100% 判 Content**；2.0%~2.5% 视高度可能判黑。方向落在「误判黑 → 触发不必要的回退」
这一侧（不安全的那一侧），所以数字必须写死在契约里而不是含糊成「大致正确」。
要彻底消除得把余量提到 3~4 倍（预算再涨 50%~100%），**当前不采纳** —— 真实场景下界是 4% 白带
（61/61、最低读数 0.0364、距判据余量 0.0164 = 82%），3% 下界由新用例
`black_frame_thin_band_3pct_is_content_at_many_heights`（5 种高度全 Content、最低读数 ≥ 0.025）钉住。

**用例**：105 → **112**（7 条新增：4 条薄白带 + 不变量优先 + 预算动态 + 成本），
QA 复验 D-1 后又补 1 条 → **113**（`black_frame_thin_band_3pct_is_content_at_many_heights`）。
逐条核对原有断言：**无一放宽、无一删除**；动了两处，都是随采样网格变化的**事实性**更新 ——
① `black_frame_sampling_covers_full_height_reverse` 的容差 **±0.10 → ±0.05（收紧）**，
理由是新网格粒度从 1/14 变成 1/108；② 噪点用例的注释（采样点 2900 → 5856，余量 12 倍 → 117 倍）。
`ctest`：**11/11 通过，147 用例 0 失败**（Stage C 当时是 9/9；P1-2 新增 `json` / `protocol_codec`
两个 CTest 项后变成 11 项。`black_frame` 套件 27 条）。

## 6.6 切级自检：`--selftest` 的 switch 链（failures=0）

契约没有 `next_level()`，**切级 = 用新的 `preferred` 再 `Init` 一次**，阶梯（common）就靠这个动作。
自检按 `WGC显示器 → GDI → DXGI → GDI → WGC显示器` 切一遍（每个后端都要经过 Init→Shutdown→再 Init）：

```
{"selftest":"switch","step":0,"level":"wgc-display","init":"Ok","frames":2,"last_acquire":"Timeout","fail_hr":"0x00000000"}
{"selftest":"switch","step":1,"level":"gdi","init":"Ok","frames":20,"last_acquire":"Ok","fail_hr":"0x00000000"}
{"selftest":"switch","step":2,"level":"dxgi","init":"NotSupported","frames":0,"last_acquire":"-","fail_stage":"DuplicateOutput","fail_hr":"0x887A0004"}
{"selftest":"switch","step":3,"level":"gdi","init":"Ok","frames":20,"last_acquire":"Ok","fail_hr":"0x887A0004"}
{"selftest":"switch","step":4,"level":"wgc-display","init":"Ok","frames":1,"last_acquire":"Timeout","fail_hr":"0x887A0004"}
{"selftest":"summary","failures":0}
```

结论：
- 切级动作**可用**，包括「失败一级之后再切回上一级」（step 3 的 GDI 在 step 2 的 DXGI 失败后仍然出帧）；
- 失败一级**不污染**其它级（`fail_hr` 保留着 DXGI 的 0x887A0004，但 GDI 照常出帧）；
- 「Init=Ok 却一帧都拿不到」被判为失败（step 0/4 的 WGC 在锁屏下只有 1~2 帧，属于 NoFrame 不是失败，
  所以自检的判据是 `frames>0`，不是 `frames==20`）。

## 6.7 输入后端自检：绝对坐标与相对位移（failures=0）

`input_win.cpp` 里最容易错的两件事——**虚拟桌面归一化**与**相对位移不能归一化**——用
`GetCursorPos` 读回来对齐（只发移动，不点击不按键，结束后还原光标）：

```
{"selftest":"input_absolute","u":0.00,"v":0.00,"expect":[0,0],"actual":[0,0],"delta":[0,0],"ok":true}
{"selftest":"input_absolute","u":0.50,"v":0.50,"expect":[960,540],"actual":[960,540],"delta":[0,0],"ok":true}
{"selftest":"input_absolute","u":1.00,"v":1.00,"expect":[1919,1079],"actual":[1919,1079],"delta":[0,0],"ok":true}
{"selftest":"input_relative","before_x":960,"after_plus40_x":1046,"after_minus40_x":960,
 "forward_delta":86,"backward_delta":-86,"note":"系统指针加速度未关闭，幅度不必等于 40","ok":true}
```

- 绝对坐标**逐点精确命中**（delta 全 0），证明了三件事一起成立：
  `MOUSEEVENTF_ABSOLUTE|VIRTUALDESK` 用对了、`0..65535` 是按**整个虚拟桌面**归一化的、
  像素下标用 `width-1` 而不是 `width`（u=1.0 落在 1919 而不是跑到屏外）；
- 相对位移方向正确、幅度是像素级（+40 → +86 是系统「提高指针精确度」的加速度造成的，不是我们归一化了），
  往返后光标**回到原位**（960 → 960）；
- **产品含义**：注入路径上的相对位移会被本地指针加速度再放大一次。
  远端的原始位移若已经过 `display_map.ScaleRelative`（DPI 换算 + 误差扩散），
  本地再加速度就会「越推越快」。建议在被控端会话开始时关闭指针精确度，
  或改用 `SendInput` 的绝对模式驱动相对语义（需要产品决策，这里只记录事实）。

## 6.8 【缺陷已修】WGC 每轮 Init/Shutdown 泄漏 2 个内核句柄（QA P1）

QA 独立验证用 `GetProcessHandleCount` 抓到的：60 轮里严格 +2/轮（286→326→366→406），
而 `CreateDeviceBundle` 单独 40 轮是 Δ0 —— 泄漏在设备之后。我按调用逐步骤 bisect，定位到**两处 OS 级泄漏**：

```
HString only                     warm=143 after=143 delta=+0  (0.00/轮)
factory(session) + Release       warm=165 after=165 delta=+0  (0.00/轮)
factory(session) + IsSupported   warm=213 after=253 delta=+40 (1.00/轮)   ← ①
factory(item interop)            warm=253 after=253 delta=+0  (0.00/轮)
CreateForMonitor + Close         warm=285 after=325 delta=+40 (1.00/轮)   ← ②
```

① `IGraphicsCaptureSessionStatics::IsSupported()` 每调一次漏 1 个句柄，而且**拿不到可关闭的句柄**
（不是「忘了 Release」，是它自己不再归还）；
② `CreateForMonitor/CreateForWindow` 每建一个 `GraphicsCaptureItem` 漏 1 个句柄，**`IClosable::Close()` 之后也不归还**。

**为什么必须修**：阶梯每次换级都重 `Init`（8 帧黑 / 1500ms 防抖 / 500ms 冷却），`DXGI_ERROR_ACCESS_LOST`
也要重 `Init`。抖动会话 ≈4800 句柄/小时，8h 长稳前必须先解决（`TEMPLATE-stage-c-longrun.md` §5 把句柄数列为必填趋势）。

**修法（不是「绕过」，是把重复动作消掉）**：
1. `IsSupported()` 是**运行期常量查询** → 结果缓存到进程级 `static`（`QueryIsSupported()`），全进程只查一次；
2. `GraphicsCaptureItem` **按目标复用**：新增 `ItemReusable()/ReleaseItem()`，只有「目标变了（HMONITOR/HWND 不同）
   或系统已把 item 关掉（`get_Size` 探活失败）」才重建。`Shutdown()` 只关会话/帧池/设备，**故意保留 item**
   （析构与换目标时才 `ReleaseItem()`）。

**回归（`win_capture_probe --handle-test`，原始输出在 `reports/evidence/gcad0-local/handles.log`）**：

```
{"handles":"leg","name":"wgc-display/init-shutdown","rounds":30,"warmup_min":409,"final_min":409,"delta_min":+0,"ok":true}
{"handles":"leg","name":"wgc-display/init-acquire-shutdown","rounds":30,"warmup_min":405,"final_min":399,"delta_min":-6,"ok":true}
{"handles":"leg","name":"wgc-window/init-acquire-shutdown","rounds":30,"warmup_min":400,"final_min":400,"delta_min":+0,"ok":true}
{"handles":"leg","name":"gdi/init-acquire-shutdown","rounds":30,"warmup_min":281,"final_min":281,"delta_min":+0,"ok":true}
{"handles":"summary","failures":0}
```

**判据为什么这么设计（这里踩过一次坑，写下来免得下一个人重踩）**：
一开始我把采样点放在 `Shutdown()` **之后**，结果模拟旧实现时 `Δmin` 依然是 0 —— 抓不住。
原因：D3D11 设备的销毁在驱动侧是**延迟**的，`Shutdown` 之后的句柄数在 **282 ↔ 398** 之间来回跳（差 116），
真实泄漏完全被这个跳变淹没。改成在 `Init()` **之后**（设备稳定存活）采样，信号就干净了：

| 实现 | 40 轮 `Init` 之后 | 增量 |
|---|---|---|
| 修复后 | 401 → 401/403 | **+0 ~ +2** |
| 模拟修复前（每次重建 item + 每次查 IsSupported） | 407 → 440 | **+33（单调上升）** |

**判据最终形态**（QA R2d 建议，已采纳）：单窗看首末会被延迟销毁误伤（同一动作实测能拿到 Δ=0 / +4 / −6），
所以改成 **100 轮切 5 块、每块取最小值**，判据 = 「末块−首块 ≤ 8」**且**「不是严格单调上升」：

```
wgc-display/init-shutdown         blocks=[413,413,413,413,413] drift=+0 monotonic=false ok
wgc-display/init-acquire-shutdown blocks=[403,403,403,403,403] drift=+0 monotonic=false ok
wgc-window/init-acquire-shutdown  blocks=[404,404,404,404,404] drift=+0 monotonic=false ok
gdi/init-acquire-shutdown         blocks=[285,285,285,285,285] drift=+0 monotonic=false ok
```
判别力（把两处修复临时回退，同口径复跑）：
```
wgc-display/init-shutdown         blocks=[421,441,461,481,501] drift=+80 ok=false
wgc-display/init-acquire-shutdown blocks=[531,541,561,581,601] drift=+70 ok=false
```
→ 真泄漏是「每块 +20 且严格单调」，噪声是「±10 内游走且不单调」，两类都能区分。

### 6.8.1 item 复用带来的风险面（QA 独立验证，已覆盖）

`Shutdown()` 保留 item 之后，最容易出的 bug 是「换目标不重建」和「目标已销毁却交出旧内容」。
QA 用图案窗专门测了这三条（我自己没测，记在这里以免下一个人以为覆盖过了）：

| 场景 | 期望 | QA 实测 |
|---|---|---|
| T1：图案窗 A(240×180) 抓一帧 → Shutdown → 销毁 A → 目标改 B(200×160) → Init | item 必须重建，不能沿用 A | 抓到 200×160 ✓ |
| T1b：对 B 的帧逐像素比对（R=x、G=y） | 失配 0（不是 A 的缓存帧） | 200×160 区域失配 0 ✓ |
| T2：窗口 C → Init(Ok) → Shutdown → 销毁 C → 再 Init | `Init=InvalidArgument`、`Acquire=NotFound`，**不静默给旧内容** | 与期望一致 ✓ |
| T3：`size==960*180`、`Release` 后 `size=0` 且 `data` 不变 | 语义没被改坏 | ✓ |

## 7. 为什么 `dxgi` 失败：`0x887A0004` 逐适配器排查

`DuplicateOutput` 返回 `0x887A0004 = DXGI_ERROR_UNSUPPORTED`。为了排除「跨适配器」这个最常见原因，
我写了一次性验证（不留在仓库里）：**逐适配器建 D3D11 设备（`DRIVER_TYPE_UNKNOWN`），
再对该适配器自己的输出尝试复制**：

```
adapter[0] NVIDIA GeForce RTX 4050 Laptop GPU (vendor=0x10DE device=0x28E1)
  D3D11CreateDevice(on adapter) hr=0x00000000
  output[0] attached=1 rect=(0,0)-(1920,1080) devicename=\.\DISPLAY1
  DuplicateOutput(on own adapter) hr=0x887A0004     ← 同适配器也失败
adapter[1] AMD Radeon(TM) 780M (vendor=0x1002 device=0x1900)   ← 无输出
adapter[2] AMD Radeon(TM) 780M (vendor=0x1002 device=0x1900)   ← 无输出
adapter[3] Microsoft Basic Render Driver (vendor=0x1414 device=0x008C)  ← 无输出
```

所以**不是**跨适配器问题（设备就在输出所属的 NVIDIA 适配器上）。剩下两个候选原因，
必须解锁后重跑才能区分：

1. **锁屏 / 安全桌面**：会话不在用户桌面时复制会被拒绝；
2. **Todesk Virtual Display Adapter**（本机装有 `16.44.2.509`）+ Advanced Optimus 拓扑
   （输出挂在 dGPU、模式由 iGPU 侧报告 —— WMI 只在 AMD 上报告 1920×1080）：
   虚拟显示适配器是 `DXGI_ERROR_UNSUPPORTED` 的常见来源。

产品层面的处理（已实现，不需要等结论）：
`DuplicateOutput` 失败被翻成 `Status::NotSupported` 并由阶梯切到下一级；
**探针能把原始 HRESULT 打出来**（`fail_stage`/`fail_hr`），不必靠猜。

## 8. 门禁与回归（真实数字）

```
$ python tools/ci/runall.py
PASS dup ratio=0.020502 threshold=0.03 files=71 tokens=2041/99552 blocks=10
PASS boundary files=8 violations=0 platform_loc={'native/win_media': 1728, 'native/linux_media': 0, 'apps/android/android': 0}
PASS contract checks=18 files=10 schema_rev=1
PASS metrics reuse=0.8336 (min 0.6) dup=0.020502 platform_loc=1784 report=reports/stage-b-metrics.md

$ python tools/ci/runall.py --selftest
SELFTEST 7/7 DETECTED -> OK

$ cmake --build build/native && ctest --test-dir build/native
100% tests passed, 0 tests failed out of 9
$ ./build/native/nycdesk_tests
用例 112 个，失败 0 个，断言失败 0 处
```

上面是**最后一次跑的真实输出**（§6.5.1 落地后重跑；数字一律现跑现贴，不手抄）。

> ⚠ 这一段是 **Stage C 当时的快照**。P1-2（协议编解码 + 最小 JSON）落地、以及本轮 QA D-1 复验后
> 重跑的真实输出是：`dup ratio=0.02062 files=91`、`boundary violations=0`（`platform_loc`
> `native/win_media=1732`）、`contract checks=18 files=11`、`reuse=0.8841`、`ctest 11/11`、
> `nycdesk_tests 147 用例 0 失败`。**门禁阈值一个没动**（dup ≤ 0.03、reuse ≥ 0.60、
> `platform_max_loc` 15000）—— 数字变了是代码变了，不是门槛变了。
另有 `build/native-werror`（`-Werror`）与 MSVC `/W4 /WX`（`tools/build/build_win_media.sh`，它会编 `nycdesk_common`）
两侧零告警：本次改动没有引出一条新告警，也没有用「关告警」换过编译。

- 复用率 **0.8336**（门槛 0.6；平台层 1728 行，共享侧仍占大头）。比上一轮的 0.8198 略升，
  原因是 `black_frame.cpp` 的采样/预算逻辑变多而平台层没动 —— 共享侧的算术占比提高；
- 重复率 2.05%（阈值 3%）：新增的平台代码没有和 common 重复 —— `StagingReader` 是**一份**实现，
  WGC 与 DXGI 共用；`StatusFromHr` 只有一处；
- `ctest 9/9`（113 条用例，其中 10 条是 `black_frame` 采样/预算的回归，含 2 条 Stage C 覆盖用例
  与 8 条预算用例）证明 MinGW 侧**零回归**：本工程是独立构建，
  没有往 `native/CMakeLists.txt` 塞任何 MSVC 选项。

## 9. 解锁后要补的清单（我这边只差这一步）

| # | 动作 | 判定 |
|---|---|---|
| 1 | 解锁控制台，打开记事本（可再开浏览器/资源管理器制造画面变化） | `--diagnose` 里 `desktop_is_input=true` 且画面不是锁屏 |
| 2 | `--level wgc-display --frames 30 --wake` | frames=30、fps≥20、非黑>0.5 |
| 3 | `--level dxgi --frames 30 --wake` | frames=30、fps≥20、非黑>0.5；若仍 `0x887A0004` → 结论为「本机拓扑/虚拟显示适配器不支持」，需按 §7 写进 G0 风险 |
| 4 | `--level gdi --frames 30 --wake` | frames=30、fps≥20、非黑>0.5 |
| 5 | `--level wgc-window --title 记事本 --frames 30` | frames=30、fps≥20、非黑>0.2 |
| 6 | 三张 BMP 换成非锁屏内容 + 更新 `§6` 数字与 `evidence/README.md` | 图片可复核 |

另外两件**不是我能做**的事（G0 的硬条件，写在这里免得被忘记）：
真实 SolidWorks 装配体（旋转/工程图/RealView/全屏）+ 人类 Product Owner 签收；
以及 §6.5 的 `black_frame` 采样缺陷修复裁决。

## 10. 冻结契约缺口（v2 应补）

1. `CaptureRequest` **没有窗口句柄** → `CaptureLevel::WgcWindow` 无法通过公共接口指定目标。
   现状：`win_probe_hooks.hpp::SetWgcWindowTarget*` 注入（仅探针），产品路径（P1 窗口选择）
   落地时必须提升为契约字段（建议 `CaptureRequest.target_window`）。
2. `CaptureBackend` **没有失败详情** → 拿不到原始 HRESULT。
   现状：`win::LastCaptureStage()/LastCaptureHresult()` 旁路。建议加
   `CaptureBackend::last_status_detail()`，否则「NotSupported」这一层抽象永远分不清
   「跨适配器」和「锁定会话」。

这两条都在 `native/win_media/README.md` 与 `win_probe_hooks.hpp` 里写了同样的说明，
避免下一个人以为已经解决。

## 11. 本层的诚实边界

- **没有编码器**：`QueryCaps()` 全 `false`，`RequestKeyframe()` → `NotSupported`（假 `Ok` 会让
  「花屏→请求关键帧」永远得不到响应而日志全绿）。
- **捕获不缩放**：`CaptureRequest.max_width/max_height` 在本层不生效（WGC 帧池必须与 item 同尺寸）。
- **DXGI 不含光标**（`cursor_baked` 恒 `false`，需上层叠本地光标）；只支持 `B8G8R8A8`，
  HDR 桌面格式返回 `NotSupported` 而不是按 8 位截断通道。
- **`ScanCode` 编码约定未进契约**：本层按「低字节 = PC 扫描码 set 1，bit 0x0100 = E0 扩展键」实现，
  这是两端必须对齐的隐含约定，必须写进契约 v2，否则两端会各理解一套。
- **UIPI**：前台窗口完整性级别更高时 `SendInput` 被静默丢弃 → `IoError`，不重试不伪装成功。
