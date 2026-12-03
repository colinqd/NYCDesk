# NYCD-113：抓屏全屏运动只到 15 fps —— 四段耗时拆解 + WGC 后端评估

分支 `perf/capture-fullmotion-fps`，base `a086cf44`。本文件同时放在仓库 `reports/NYCD-113.md`
与 `~/.capy/drive/captain-captain/reports/NYCD-113.md`。

## Outcome

**结论一句话**：瓶颈不在「抓屏」一跳，在「抓屏 + 缩放」两跳之和顶到 33.3ms 的帧预算，而且
整条管线是**单线程串行**的 —— 抓屏那 16ms 里编码器空转，编码那 2.4ms 里不抓屏。Paced 模式下
GDI 端点实测 **25.5 fps**（三次重复 23.4–23.8），换 WGC 到 **30.3 fps**（28.4–29.9），
但 Σ 仍只剩 4–7ms 余量。

### 1. 四段耗时（本机，150 帧，`--like-host --text-protect`，探针口径）

负载：`drag` = 一块接近全屏的窗在两处之间来回位移（整屏脏区，等价真机「拖目标窗口」）；
`local` = 右下角 320×240 小窗动画。激励跑在**独立进程**，不占被测线程。

| 负载 | 后端 | 抓屏 p50 | 缩放 p50 | 判脏 | 文字保护 | 编码 | 发送 | Σ p50 | 天花板 | 周期 p50 | Σ p95 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| drag  | gdi        | **16.40** | **15.11** | 0.18 | 2.43 | 2.44 | 0.09 | 36.66 | 27.3 fps | 40.45 | 51.70 |
| drag  | wgc-display| **5.11**  | **18.91** | 0.22 | 2.52 | 2.65 | 0.10 | 29.51 | 33.9 fps | 30.36 | 57.44* |
| local | gdi        | 18.55 | 13.70 | 0.19 | 2.44 | 2.67 | 0.13 | 37.68 | 26.5 fps | 38.17 | 50.33 |
| local | wgc-display| 4.78  | 19.69 | 0.21 | 2.62 | 2.27 | 0.08 | 29.65 | 33.7 fps | 30.41 | 55.27* |

单位 ms。`*` WGC 的 p95 里混着「等下一帧」的时间（`Acquire` 是阻塞等 DWM 出帧，预算
`FrameAcquireBudgetUs`），那不是 CPU 成本 —— 同一轮的 `timeouts` 分别是 1 和 3。
判脏/文字/编码/发送四跳在两种后端下一致，说明差异确实只在抓屏与缩放。

**paced 模式**（按 `host_runner.cpp:1271-1278` 的三行节拍规则跑，150 帧）：

| 负载 | 后端 | 周期 p50 | 等效 fps |
|---|---|---|---|
| drag  | gdi | 39.18 | 25.5 |
| drag  | wgc | 33.03 | 30.3 |
| local | gdi | 37.06 | 27.0 |
| local | wgc | 41.88 | 23.9（3 次 Timeout，等帧被计入，**不可比**）|

三次独立重复（drag, paced）：gdi 42.7 / 42.6 / 42.0 ms（23.4–23.8 fps）；wgc 35.2 / 34.7 / 33.5 ms
（28.4–29.9 fps）。本机同时在跑生产宿主（PID 22200）与桌面壳，逐次方差约 ±3ms。

### 2. 两个微基准（把两跳各自再拆一层）

`--bitblt-split`（同一块屏、同一时刻、150 次）：

```
gdi_bitblt size=1920x1080 srccopy_p50=14.39 p95=18.11  captureblt_p50=14.26 p95=18.34
```

→ **`CAPTUREBLT` 一分钱都不省**（14.39 vs 14.26）。14–18ms 就是 1920×1080 合成桌面的
一次全量读回成本，与内容是否在动、与分层窗口取值都无关。这条推翻了「全屏运动让 BitBlt 变慢」
的假设：**GDI 抓屏慢是常态，不是运动时才慢**。

`--scale-split`（1920×1080 → 1080×606，同一目的表面，150 次）：

```
src=dib  mode=halftone     p50=9.59 p95=21.21
src=heap mode=halftone     p50=9.11 p95=21.29
src=dib  mode=coloroncolor p50=0.34 p95=0.66
src=heap mode=coloroncolor p50=0.32 p95=0.57
```

→ 缩放这一跳 **97% 是 `SetStretchBltMode(HALFTONE)` 的滤波成本**（`frame_scaler_gdi.cpp:112`），
源缓冲是 DIB 还是堆内存无关（9.59 vs 9.11）。p95 21ms 说明它还会抖。
HALFTONE 是有意的质量选择（三倍下采样后文字还能认），所以这不是「改成 COLORONCOLOR 就完了」，
见下面的修法。

### 3. 抓屏是轮询还是事件驱动？有没有 33ms 边界？抓屏线程里有没有该异步的事？

- **轮询**。主循环 `host_runner.cpp:2680` 每拍调一次 `pump_video()`（`:2692`），`pump_video`
  自己用 `now_us < next_frame_us` 判断该不该取帧（`:1271`）。**抓屏本身是同步阻塞的**：
  GDI 无条件 `BitBlt`（`capture_gdi.cpp:132`）；WGC/DXGI 在 `Acquire` 里阻塞等新帧。
- **33.3ms 边界确实把上限钉死，但钉的方式和猜测不同**：`:1275-1278` 是「到点才取 + 不追帧」，
  所以观察到的周期 = **max(Σ各段, 33.3ms)**。Σ 小于 33.3 时周期被钉在 33.3（证据：wgc/drag
  Σ=26.60 而周期 33.03）；Σ 超过 33.3 时周期等于 Σ 本身（证据：gdi/drag Σ=37.97 而周期 39.18）。
  也就是说**没有 20–25 fps 这种中间档**：一旦 Σ 越过 33.3，fps 按真实耗时连续下滑，
  而 Σ 的 p95（50–58ms）就是用户看到的「一会儿 15」。这条规则本身没有错（不追帧是对的），
  错的是它上面的 Σ 没有余量。
- **抓屏线程里做了一堆本该异步的事**：缩放（`:1415-1507`）、判脏（`:1594`）、弱链路上的
  文字检测 + 区域锐化（`:1731`、`:1752`）、NV12 转换与编码提交（`:1814`）、取包 + 发送
  （`drain_encoded`，`:1854`）全在同一条线程里串行。唯一异步的只有 MF 编码器内部的队列
  与 `SendQueue`，但「喂进去」和「取出来发」都在这一条线程上。

## 行号对照（本报告写完时 main 已经前进）

本报告的行号按分支 base `a086cf44` 写。`main` 已到 `7b3240f6`（IDR 记账那批动了 host_runner），
合过去之后同一批锚点落在：

| 锚点 | a086cf44（本报告） | 7b3240f6（main） |
|---|---|---|
| `pump_video` 定义 | 1254 | 1290 |
| 节拍三行（到点才取 / 不追帧） | 1271–1278 | 1307–1314 |
| `capture->Acquire(&frame)` | 1305 | 1341 |
| 主循环里调 `pump_video()` | 2692 | 2738 |
| `capture_forced` 不降级 | 532 | 542 |
| e2e 钉死 `--capture gdi` | 161 | 161（未动） |
| e2e fps 取 max / 下限 15 | 967 / 972 | 967 / 972（未动） |
| 自适应 30→15→10 | adaptive_rate.hpp:10 | adaptive_rate.hpp:9 |

## 根因

### 为什么会这样

1. **结构性**：一帧的全部工作串行跑在一条线程上，周期 = max(Σ, 33.3ms)。Σ 的 p50 已经
   36–38ms（GDI 端点），p95 50–58ms —— 从设计上就不可能在全屏运动时稳住 30fps。
2. **两跳各吃半个预算**：GDI BitBlt 16–18ms（内容无关，见 §2）+ HALFTONE 缩放 13–19ms
   （孤立 9.6ms、p95 21ms）。这两跳加起来 30–37ms，编码只占 2.4ms —— 真机日志里
   `encoder_latency p50=2.7ms` 与「只有 15fps」能同时成立，正是因为钱花在这两跳上。
3. **换后端只解决一半**：WGC 把抓屏从 16.4 降到 5.1ms，但缩放那一跳从 13–15ms 变成 17–19ms
   （同一个 `GdiFrameScaler`，孤立实验证明与源缓冲类型无关 —— 是执行顺序/争用，**未定因**），
   于是 Σ 从 36.7 只降到 29.5，余量 4ms，p95 一抖照样掉帧。

### 为什么以前没发现

1. **验收脚本钉死了兜底后端**：`tools/test/e2e/android_control_e2e.ps1:161` 写死
   `--capture gdi`，配合 `host_runner.cpp:532`（`capture_forced` 时只试一级、失败不降级），
   每轮量的都是被设计成「WGC 被策略禁用/会话被占满时才用」的 GDI 兜底路径。产品默认走 WGC
   （`interfaces.hpp:38` 的 `preferred{WgcDisplay}`），**这条路径从来没进过验收**。
2. **fps 判据取最大值**：`e2e:967` 取所有 `video_live` 秒里的**最大** fps，一分钟里只要有一秒
   29 就绿。下限 15（`e2e:972`）又恰好等于自适应最低档（`adaptive_rate.hpp:10` 的 30→15→10），
   判据从一开始就贴在地板上，而「贴地板」和「贴着下限过」在日志里长得一模一样。
3. **自适应把上限写死了，看起来像抓屏慢**：真机日志
   `build/e2e/android-control/host-measure.log:191` 有
   `adaptive step=fps from=30 to=15 reason=loss`，之后所有 `video_live` 都是 `fps_target=15`
   （同文件 :207、:230）。`fps_target=15` 意味着 `frame_interval_us=66.6ms`，**此后永远不可能
   超过 15fps**；观测者看到的「只有 15」里，至少有一部分是我们自己把节拍调慢了。
4. **只有编码器有逐帧计时**：宿主的 `encoder_latency`（`host_runner.cpp:861-866`）是唯一的每帧
   计时，它指向「编码不是瓶颈」；抓屏只有 `NYCDESK_CAPTURE_TRACE=1` 才打
   （`media_engine.cpp:126`），e2e 没开；**缩放与发送没有任何计时**。所以「四段里哪一段贵」
   这个问题在今天的代码里根本查不出来。

## PR

不作 PR（用户 2026-11-26 明确暂不同步 GitHub）。改动都在本地分支
`perf/capture-fullmotion-fps`（base `a086cf44`；head 随文档提交变化，以
`git -C D:/MyProg/NYCDesk log --oneline -1 perf/capture-fullmotion-fps` 为准）：

| 文件 | 改动 |
|---|---|
| `tests/hil/gcad0/probe/frame_pipeline_probe.cpp` | 新增：四段管线探针（抓屏/缩放/判脏/文字/编码/发送 + `--paced` 节拍复现 + `--bitblt-split` + `--scale-split` + `--stimulus-only` 子进程激励） |
| `tests/hil/gcad0/probe/stimulus_window.hpp` | 新增：从 `win_capture_probe.cpp` 抽出的激励窗（两份探针共用，含 `StartAt` 指定位置） |
| `tests/hil/gcad0/probe/win_capture_probe.cpp` | 删掉本地 `Stimulus` 类，改用共用头（行为不变） |
| `native/win_media/CMakeLists.txt` | 新增 `frame_pipeline_probe` 目标（`/W4 /WX`，链 `ws2_32`） |
| `tools/hil/frame_pipeline_bench.sh` | 新增：一条命令跑完矩阵，产物落 `reports/evidence/frame-pipeline/<tag>/` |
| `tools/ci/rules.toml` | authgate 白名单登记新脚本（理由：本机回环、量耗时、身份握手会污染测量） |

**复现命令**（仓库根，先 `bash tools/build/build_win_media.sh`）：

```bash
# 一键跑完：bitblt 拆分 + 缩放拆分 + 4 个（后端×负载）×（是否 paced）组合
bash tools/hil/frame_pipeline_bench.sh

# 单点复现
build/win_media/frame_pipeline_probe.exe --level gdi        --motion drag --frames 150 --text-protect --paced
build/win_media/frame_pipeline_probe.exe --level wgc-display --motion drag --frames 150 --text-protect --paced
build/win_media/frame_pipeline_probe.exe --bitblt-split --frames 150     # 需先起 --stimulus-only
build/win_media/frame_pipeline_probe.exe --scale-split  --frames 150
```

证据：`reports/evidence/frame-pipeline/20261203-152455/`（每项的 `.err` 有人读行，`.out` 是
JSON 单行，`summary.tsv` 是汇总）。

## WGC 后端评估

**它已经在仓库里**：`native/win_media/capture_wgc.cpp`（681 行，ABI 直连，无 C++/WinRT 依赖），
`CaptureLevel::WgcDisplay` 是阶梯首选。所以「新写一条后端」不成立，真正要做的是**让它进验收**。

- **收益（同负载 paced，drag）**：25.5 → 30.3 fps（周期 39.2 → 33.0ms）；抓屏 16.4 → 5.1ms。
- **代价**：S。产品默认已经是 WGC，改动只是 `android_control_e2e.ps1:161` 去掉 `--capture gdi`
  （或加一轮「默认阶梯」并在判据里分开报两级）。判据下限 15 **不动**。
- **风险**：
  - Win10 **1809 之前没有 WGC**：`GraphicsCaptureSession::IsSupported` 已挡，返回
    `NotSupported` → 阶梯降级（`media_engine.cpp:57-63` 的映射）。降级是静默的，所以
    `capture.state` 那条事件必须被验收读（`capture_degraded`）。
  - Win11 的黄框授权：`IsBorderRequired=false` 可能失败，已有如实读数
    `LastWgcSessionBorderRequired()`。
  - HDR / 10bit 桌面：`StagingReader::Read` 只认 `B8G8R8A8_*`，其余返回 `NotSupported`
    → 整级不可用，会退到 DXGI/GDI。
  - **窗口捕获 ≠ 屏幕捕获**：`WgcWindow` 抓的是窗口自身内容（被遮挡也完整），且尺寸不等于
    显示器尺寸，`display_geometry_changed` 那条比对会一直不符 —— 代码已经按级别豁免（`:977-980`）。
  - WGC 出帧由 DWM 合成节奏驱动，**静止桌面会 Timeout**。这是正确语义，但意味着「用 WGC 跑
    帧率判据」必须保证激励真的在动，否则量到的是「画面没变」。
- **剩余瓶颈与下一步（M）**：换 WGC 之后缩放（17–19ms）成了最大一跳。真正的修法是**在 GPU 上
  缩放**：WGC 的帧本来就在 D3D11 表面上，用 VideoProcessor/着色器缩到 1080×606，只读回 2.6MB
  （现在读回 8.3MB 再在 CPU 上 HALFTONE 重采样）。预期 Σ 降到 10–12ms，p95 也有余量。
  GDI 兜底那一侧另有一条小修：只 `BitBlt` 裁剪矩形（1/3 像素），便宜且不影响质量。

## 断言与「我怎么让它红过」

1. **authgate**：新脚本带 `--allow-unauthenticated` → `FAIL authgate ... unlisted=1
   tools/hil/frame_pipeline_bench.sh:104`；在 `rules.toml` 登记理由后 → `allowlisted=40
   unlisted=0 stale=0`。
2. **MSVC `/W4 /WX`**：第一版探针写成 `engine->Shutdown()` → `error C2039: "Shutdown" 不是
   "MediaEngine" 的成员`；改成 `Stop()` 后全量重建 **0 告警**（`build_win_media.sh` 的 PASS 行）。
3. **抓屏段真的在量那一跳**：只把 `--level gdi` 换成 `--level wgc-display`，同负载同帧数下
   抓屏从 16.40 → 5.11ms（其余四段不变）。数字不动就说明探针量错了对象。
4. **缩放段**：`--scale-split` 在**同一目的表面、同一缓冲**上只换 `SetStretchBltMode`，
   9.59 → 0.34ms。
5. **节拍规则**：`--paced` 下 Σ<33.3 那格周期被钉在 33.03（wgc/drag），Σ>33.3 那格周期等于
   Σ（gdi/drag 37.97 → 39.18）—— 同一段代码两种输入给出两种结论，说明「周期 = max(Σ, 33.3)」
   是被测出来的，不是推出来的。
6. **门禁 9/9 + selftest 38/38 + `gen.py --check` 12 文件一致**（见 Needs 段的完整数字）。
   dup：`ratio=0.014122 tokens=14048/994790 cap=14922 headroom=874 blocks=10` —— **余量一分未动**。
   如实说明原因：新代码落在 `tests/hil/**`（`rules.toml:48` 的 exclude_globs 里 D-013 明确排除的
   验证脚手架）与 `tools/hil/*.sh`（`.sh` 属 tooling 后缀，默认不纳入 3% 判定），实测把两个新文件
   移走后 dup 行逐字节相同（`14048/994790`、`661 files`、同一 `input_digest`）。也就是说
   **新代码没有推高重复率，但也不在门禁的观测范围内**；两份探针共用的激励窗仍按规矩抽成了
   `stimulus_window.hpp`，没有复制一份。

**NOT-PROVABLE（试过，红不了 / 跑不了）**：
- 「设备上 15 fps 的完整构成」：本机只复现到 23.5–25.5 fps，差的那 ~10ms 没归因到具体段。
  候选：真机 send 走 WiFi 阻塞（本机回环 send 只有 0.1ms）、真机桌面内容比激励窗更复杂、
  Android 端 video_feedback 驱动自适应降档。要证需要下面「Needs」里那个时间窗。
- 「真宿主 + 真客户端」这一口径（`frame_pipeline_bench.sh --session-only`）**没跑成**：
  本机有生产宿主在跑（PID 22200 / 端口 7812），`--profile test` 按设计拒绝启动
  （`host_instance ... reason=production_running`）。脚本里这一段的 4 个 FAIL 就是它，
  不是探针失败。

## Needs

1. **一个生产宿主停掉的时间窗**（10 分钟），用来跑 `--session-only`：真 host + 真 client 走回环、
   `NYCDESK_CAPTURE_TRACE=1`，把宿主自己的 `capture_frame copy_us` 与探针的抓屏段对一遍。
   只有这一条能证明「宿主抓屏 = 探针抓屏」，也能定位那 ~10ms 的缺口。
2. **拍板**：`android_control_e2e.ps1:161` 的 `--capture gdi` 要不要去掉（或加一轮默认阶梯）。
   这是判据口径的改动，不是阈值改动，界面是「验收跑哪个后端」，**下限 15 不动**。
3. 若要继续压：GPU 缩放（M）+ GDI 只 BitBlt 裁剪矩形（S）由谁做，报一句就行。

## 门禁与三端

| 项 | 结果 |
|---|---|
| 门禁 `python tools/ci/runall.py` | **9/9 PASS**（dup / boundary / common_sync / contract(29 项, rev 22) / scancode / secret / trustpin / authgate / metrics）|
| dup | `ratio=0.014122 tokens=14048/994790 cap=14922 headroom=874 blocks=10` |
| `runall.py --selftest` | **38/38 DETECTED -> OK**（CREW 里写的是 36，实测 38，如实报） |
| `python protocol/codegen/gen.py --check` | `codegen check: 12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |
| MSVC `/W4 /WX` 全量 | PASS，**0 告警**（`build/win_media/build.log`） |
| MinGW `ctest`（`build/ci/common-mingw-debug`） | **61/61 Passed**，27.5s（本次改动不触碰 MinGW 工程，仅做回归） |
| Flutter / Android / Go / Linux | 未跑：本次改动只碰 `tests/hil`、`tools/hil`、`tools/ci/rules.toml` 与 `native/win_media/CMakeLists.txt`，四端源码零改动 |

## Cost

一个线程一轮，约 1.5 小时墙钟（其中 bench 实际运行约 6 分钟；其余是读码、建环境、
被生产宿主挡住的 session 口径尝试）。没有动真机、没有注入输入、没有碰主工作区。

## Lesson

1. **「验收跑的是哪个后端」是会漏水的那种前提**。这里产品默认 WGC、验收钉 GDI，于是两年来
   所有人讨论的帧率都是同一条备注为「兜底」的路径的成绩。以后任何性能判据旁边都应该写一行
   `capture_level=`，判据读它、报告抄它。
2. **判据取 max 等于没有判据**。`video_live` 的 max 只要有一秒好就绿，而下限 15 又恰好等于
   自适应最低档 —— 判据和被测对象的调节范围重合了。要么取 p50，要么要求「整段都在动」的窗口
   里 fps 的中位数，而不是最大值。
3. **「谁慢」这个问题不该靠猜**：四段里只有编码有计时，缩放与发送从来没有。这次加的三段计时
   （缩放/判脏/文字）证明了两件事：编码不是瓶颈（2.4ms）、缩放是（13–19ms，且是滤波模式买的）。
   没有计时的那两跳，在报告里只能写成「大概是抓屏」。
4. **`CAPTUREBLT` 背了两年的锅**：14.39 vs 14.26ms，一分钱不省。真正的成本是「全量读回
   1920×1080 的合成桌面」这个动作本身，与分层窗口、与画面是否在动都无关。
5. 本机 bench 只能把 15 复现成 24 —— **复现不到并不等于假设成立**。差的那 10ms 我留成
   NOT-PROVABLE 而不是硬凑一个解释，因为「凑一个」会让下一个线程照着错的方向改。
