# NYCD-134 WGC 采集链的无限等待，与「一整拍到底花了多久」这只表

分支 `fix/wgc-stall`（本地提交，未 push）。全部数字本机实测，构建目录 `D:/CapyData/build/nycd134-{mingw,msvc}`，
日志目录 `~/.capy/work/nycd-134/`。

## 0. 结论

**一、任务前提被证据推翻了一半。** NYCD-132 那次 7–9 秒停顿**不是**在 WGC 调用里测到的：
唯一的慢拍计时区间只包着 `session.Pump()`，而所有采集调用都在紧随其后的 `pump_video()` 里 ——
采集路径从来没有被计时过。`level=wgc` 只是后端名，不是证据（§1）。

**二、采集链上确实有一处按定义无限等待的调用**，而且每取一帧都走一次：
`StagingReader::CopyOut` 里的 `ID3D11DeviceContext::Map(..., D3D11_MAP_READ, flags=0)`。
`flags=0` 的语义就是「一直等到 GPU 做完」，没有任何上界。已改成
`D3D11_MAP_FLAG_DO_NOT_WAIT` + 100 ms 截止；超时返回 `Status::Busy`，会话层据此**降一档后端**
并打 `capture_fallback from=<level> reason=acquire_timeout to=<next>`（§2、§3）。

**三、新判据**：会话循环**一整轮**（读 socket + 采集 + 编码 + 发送）的时长分布，60 秒窗口内
**p99 ≤ 100 ms、max ≤ 250 ms**。真机 WGC 三轮实测 `p99=64 ms / max=91.7 ms`（§4）。

**四、红证据双向成立**：卡 2 秒的假采集后端 → `host_slow_loop dur_us=2014163 pump_us=92`（红）；
不卡的后端一条慢拍都没有（绿）；e2e 整轮：400 kbps 那轮 **FAIL**（`pump_us=1314219` = 同步写，
NYCD-132 未合入 main 的那条缺陷），不限速那轮 **PASS**（`p99=150us max=8208us`）（§5）。

## 1. 归因：那 7–9 秒不在采集调用里（推翻前提）

证据全部来自 NYCD-132 自己留下的 `~/.capy/work/nycd-132/after2/{host,client,proxy}.log`。

1. **计时区间不含采集**。`host_slow_tick` 的计时是 `tick_begin → session.Pump() → tick_us`
   （`native/common/src/session/host_runner.cpp:3192-3196`，NYCD-132 分支 `2807fbb9` 同一位置），
   而 `pump_video()` 在它**之后**（同文件 `:3223`）。那次的值是 `dur_us=7009854`，也就是说
   这 7 秒落在 `session.Pump()` 里面；`pump_video`（`TryGetNextFrame`/`Close`/`Map` 全在这里）
   **一个计时点都没有**。
2. **同窗口不是写、不是采集故障**。`tx_blocked_us=1951513` 从 n=17 到 n=23 一动不动，
   `txbuf_before=txbuf_after=3672`；`video_stall ... capture_faults=0 encoder_faults=0`，
   收尾 `capture_recoveries=0` —— 没有降级重连，采集链上没有走过任何"出故障"的路径。
3. **停的是宿主进程，不是机器**。代理逐秒转发（`proxy.log` `fwd dir=up wall_us=179635295147…`
   到 `…9585…` 每 ~1.0 s 一条），客户端自己的 `fb_tx wall_us=` 在那 7 秒里
   **一秒一条、一条不缺**（`1796352953467869 / 954468774 / 955481674 / 956483168 / 957497424 /
   958511225`），而宿主把 6 个样本攒到 `959471843` 才一拍读完 —— 客户进程正常，宿主进程停了。
4. 同一条 `client.log` 说明磁盘写入没有停（客户端的日志每秒都在落盘），所以"stdout 被磁盘卡住"
   这条也不成立。

**结论**：这一次停顿发生在 `session.Pump()` 内部，`pump_us` 以外的任何采集调用都没有被它经过；
其内部子阶段（读、分发、写）在当时的日志里**不可分**。要归因，必须先有采集侧的计时 —— 这就是 §4。

**这只是不是"没有就别修"**：不是。`Map(flags=0)` 是链上唯一按语义无限等待、且每次取帧都走的调用
（§2），而「一拍被堵住」这种用户级症状在旧的日志里**没有守卫**。两件事一起修。

## 2. 归因表：WGC 采集链上的同步调用 / 最坏等待 / 超时现状

只有"会不会无限等"这一列是有意义的判据 —— 所以每一行都给出等待的**来源**，不接受"偶发/驱动问题"。

| 调用 | 位置 | 最坏等待从哪来 | 改前超时 | 改后 |
|---|---|---|---|---|
| `ID3D11DeviceContext::Map(staging, D3D11_MAP_READ, flags=0)` | `native/win_media/media_engine.cpp:456`（改后 `:465-480`） | `flags=0` = **等到 GPU 把 `CopyResource` 做完**；驱动复位/TDR 期间不返回。每取一帧一次 | **无** | **100 ms 截止**（`kGpuReadDeadlineUs`），`DO_NOT_WAIT` 轮询；超时 `Reset()` staging 并返回 `Status::Busy` |
| `CopyResource`（入队） | `media_engine.cpp:414` | 只入队，不等 GPU | 无（且不需要） | 不变 |
| `IDirect3D11CaptureFramePool::TryGetNextFrame` | `capture_wgc.cpp:583`、`:605` | WinRT 调用，**没有超时参数**；DWM 生产者挂住 = 调用不返回 | 无 | **未兜住**（见 §7.1） |
| 帧对象 `IClosable::Close` | `capture_wgc.cpp:609`、`:617`、`:654` | 把缓冲还给 DWM，同上无超时参数 | 无 | 未兜住 |
| `IDirect3D11CaptureFramePool::Recreate` | `capture_wgc.cpp:554` | 文档要求"没有未归还的帧"才安全；坏情况下阻塞（只在内容尺寸变化时调用） | 无 | 未兜住 |
| `IGraphicsCaptureItemInterop::CreateForMonitor` | `capture_wgc.cpp:415` | 已知可阻塞数秒；非交互会话直接 `0x80070005` | 无 | 未兜住（`Init` 路径；不在会话循环里逐帧走） |
| `GraphicsCaptureSession::StartCapture` / `put_Is*Enabled` / `put_IsBorderRequired` | `capture_wgc.cpp:519`、`:525`、`:495`、`:510` | WinRT 调用，无超时参数 | 无 | 未兜住（`Init` 路径） |
| 属性读取 `item->get_Size` / `frame->get_ContentSize` / `frame->get_Surface` | `capture_wgc.cpp:424,441`、`:615`、`:632` | 同一套 WinRT 无超时语义，正常是微秒级 | 无 | 未兜住 |
| `Acquire` 的取帧轮询循环 | `capture_wgc.cpp:580-598` | 有 `acquire_budget_us_`（`FrameAcquireBudgetUs`，15–100 ms）夹住 | 有 | 不变 |
| `WgcCapture::Acquire` 整体 → 会话层 | `host_runner.cpp:1636` 起（`capture->Acquire`） | **改前没有任何人量它** | 无 | 整拍计时 + `host_slow_loop`（§4） |

一句话读法：**`Map` 从"无上界"变成了"最多 100 ms + 降档"**；其余 WinRT 调用在 API 层面就没有
超时参数，唯一能兜住它们的是一个看门狗线程（§7.1，未做，理由写在那一节）。

## 3. 改了什么

| 位置 | 改动 | 为什么 |
|---|---|---|
| `native/win_media/media_engine.cpp:453-482` | `CopyOut` 的 `Map` 改成 `D3D11_MAP_FLAG_DO_NOT_WAIT` + 100 ms 截止；超时 `Reset()` + `Status::Busy` | 语义上唯一"无限等"的调用，每次取帧都走 |
| `native/common/src/session/host_runner.cpp:1146-1200`（新增 `fallback_capture`） | 采集**超时**→ 按阶梯试下一档；成功打 `capture_fallback from=<level> reason=acquire_timeout to=<next>` | 同一级重建只会再撞同一个阻塞点；GDI 不走 GPU 读回 |
| `host_runner.cpp:1651-1660` | `Acquire` 返回 `Busy` 时调用 `fallback_capture("acquire_timeout")`（只在进入故障那一拍） | 不在故障持续期每帧刷日志 |
| `host_runner.cpp:3440-3456` | `--capture X`（`capture_forced`）时不换后端，只打 `capture_fallback … to=none forced=1` | 显式选择不许被偷偷改掉 |
| `native/common/include/nycdesk/media/tick_span.hpp` + `src/media/tick_span.cpp` | `TickSpanWindow`（22 个桶，6 个数量级）+ `TickSpanBudget{p99 100 ms, max 250 ms}` + `WithinBudget` | 判据的边界值必须被单测钉住 |
| `host_runner.cpp:3159-3200`、`:3459-3480` | 每轮循环 RAII 计时（含 `return` 出口）；每 60 秒打一行 `loop_span window_s=… samples=… p50_us=… p99_us=… max_us=… budget_ok=…`；整拍 ≥100 ms 打 `host_slow_loop dur_us=… pump_us=…` | 让「一拍被堵」第一次有账，并能区分"堵在读/写 socket"还是"堵在采集/编码" |
| `native/common/CMakeLists.txt`、`native/win_media/CMakeLists.txt` | 新 TU 进两份清单 | `common_sync` 门禁盯的正是"MinGW 绿、发布构建炸" —— 这次它先炸了（MSVC LNK2019） |
| `tools/test/e2e/video_congestion_e2e.sh`（新增 A7/A7b） | `loop_span` 的 p99/max 断言 + `host_slow_loop` 最大值 | 判据必须有人守着 |
| `tests/native/host_tick_span_test.cpp`（5 条）+ `tests/support/stalling_capture_backend.hpp` | 真跑 `RunHost` 的坏/好输入 | 红/绿证据 |
| `tests/support/host_log_line.hpp`；`tests/native/host_black_frame_test.cpp` 改用它 | 抽出 `Has/LastLine/Field` | 新测试不许再贴一遍（CREW 2026-12-01） |

## 4. 判据与真机数字

**判据**：60 秒窗口内，**一整轮循环**的 p99 ≤ 100 ms、max ≤ 250 ms。量的是整轮（不是 `session.Pump`），
所以任何一跳无上界的阻塞都会顶到这条线上。

真机（`--capture wgc`，400 kbps 限速 20 s 后放开，180 s）：

```
loop_span window_s=60 samples=2149 p50_us=64000 p99_us=64000 max_us=91680 budget_p99_us=100000 budget_max_us=250000 budget_ok=1
host_slow_loop dur_us=118206 pump_us=84
```

第二行是这只表的价值所在：有一拍花了 **118 ms**，其中读/写 socket 只占 **84 µs**，
其余全在 `pump_video`（采集/编码）里。旧日志对同一件事只会输出一句 `video_stall level=wgc`。

## 5. 红/绿记录

**① 单测层面（真宿主 + 假后端，`ctest -R host_tick_span`，5/5 通过）**

| 输入 | 观察 | 断言 |
|---|---|---|
| 假后端每次 `Acquire` 卡 2000 ms | `host_slow_loop dur_us=2014163 pump_us=92` | 整拍 ≥ 2 s（红）且 `pump_us` < 200 ms（不在 socket 侧） |
| 假后端不卡 | 一条 `host_slow_loop`/`capture_fallback` 都没有，`acquires=10` | 绿 |
| 第 2 帧后 `Acquire` 返回 `Busy` | `capture_fault reason=Busy level=wgc` + `capture_fallback from=wgc reason=acquire_timeout to=gdi` | 降**一档**，且可 grep |
| 同上但 `--capture` 显式（`capture_forced`） | `capture_fallback from=wgc reason=acquire_timeout to=none forced=1` | 不许偷偷换后端 |
| 判据函数本身 | 6 万拍 40 µs + 一拍 150 µs → `p99=50 µs, max=150 µs` → 绿；混入一拍 2 000 000 µs → 红；99 拍 120 ms → `p99=128000 µs` → 红 | p99 与 max 各自能红，且互相不能顶替 |

**② e2e 脚本整轮跑（`tools/test/e2e/video_congestion_e2e.sh`，本分支的树 = main 基线）**

| 轮 | 参数 | A7 | 最慢一拍 | 归因 |
|---|---|---|---|---|
| 限速 400 kbps、20 s 后放开 | 默认 | **FAIL** `p99=200us max=1326693us` | `host_slow_loop dur_us=1317918 pump_us=1314219` | **读/写 socket**：`tx_blocked_us` 累计 18.7 s、`flush_max_us=1313997` —— 正是 NYCD-132 修掉的那条"整块同步写"，本分支的基线（main）还没有那个修法 |
| 不限速 | `--rate-kbps 0 --expect clean` | **PASS** `p99=150us max=8208us` | 0 条 `host_slow_loop` | 无阻塞 |

这一对红/绿不是凑出来的：限速那轮的红色**确切地**落在 `pump_us`（= 同步写）上，
不限速那轮降了三个数量级。它同时说明两件事：A7 抓的是真的坏事；**`fix/wgc-stall` 单独合并后
在 400 kbps 下仍然会红，因为那条写阻塞要等 NYCD-132 合进来**（见 §7.7）。

**③ 断言本身会不会红（把脚本里的 A7 段用 `sed` 原样抽出来跑，不是重抄）**

```
--- BAD:
FAIL A7-tick-span 60s 窗口 samples=1830000 p99=45000us max=7010000us（要求 p99<=100000、max<=250000）
FAIL A7b-slow-loop 最慢一整拍=7009854us
--- GOOD:
PASS A7-tick-span 60s 窗口 samples=1830000 p99=45000us max=180000us
PASS A7b-slow-loop 最慢一整拍=0us
```

坏输入用的是**现场那一次的真实数字形状**（`max_us=7010000`、`host_slow_loop dur_us=7009854`），所以我红的
就是 NYCD-132 那条停顿本身。

## 6. 复现：本机 2 次尝试都没复现（如实）

命令（脚本 `~/.capy/work/nycd-134/repro-wgc.sh`，独立 `--identity-dir`/`--instance-dir`/`--settings-file`，
端口全部 `127.0.0.1:0` 由内核分配，**没有碰 7812**）：

```bash
WORK=$HOME/.capy/work/nycd-134/e2e-repro bash ~/.capy/work/nycd-134/repro-wgc.sh   # 180 s，400 kbps，20 s 放开
```

| 轮 | 树 | 时长 | `host_state` | `video_stall` | `host_slow_tick` | 客户端 |
|---|---|---|---|---|---|---|
| 1 | main（未改） | 180 s | `capture_level=wgc capture_degraded=0 encoder=mf_software` | **0** | **0** | exit=0，收满 180 s |
| 2 | 本分支 | 180 s | 同上，`capture_diag backend=wgc_display stage=ready cursor_baked=1` | **0** | **0** | exit=0 |

WGC 在本机**能用**（`capture_diag backend=wgc_display stage=ready`、`capture_frames` 正常增长），
所以不是「无交互会话拿不到帧」那条理由；是**这个故障本身太稀**（NYCD-132 在约 10 轮里撞到 1 次）。
「无法复现」的如实口径到此为止，不用"偶发/驱动问题"替它下结论。

## 7. 未验证 / 风险 / 待拍板

**7.1 WinRT 那几个调用仍然没有上界（未做，给原因）**：`TryGetNextFrame`、帧 `Close`、`Recreate`、
`CreateForMonitor`、`StartCapture` 都没有超时参数。要在 API 层面兜住它们，只有一条路：把整段采集调用
放到一条工作线程上，主循环带截止时间等它；超时就**放弃这一代后端**（不能 `Shutdown` 一个线程正在使用的
对象）并降档，卡住的线程等它自己回来再回收。代价是：`Init/Shutdown` 与工作线程之间的所有权、进程退出时
的 UAF 都得重新设计，而**本机复现不出 WGC 卡死**，这条机制没有任何输入能验它 —— 按 CREW「不能试红的
断言不算断言」，我没有写一个永远没人跑过的线程机制塞进产品路径。建议作为独立条目另开：先造得出
「WGC 调用卡住」的可控输入（例如 interop 钩子里注入），再上机制。

**7.2 `Map` 的 100 ms 截止在真机上没有被触发过**：三轮真机 WGC 里一次都没有超时（p99 64 ms、
max 91.7 ms）。所以「超时 → `Status::Busy` → 降档」这条链路的**平台侧**只在单测的假后端上验过
（模拟 `Busy`），`Map` 超时本身没有被真触发。要真有把握，得让 GPU 忙到超过 100 ms（例如同时跑一条
4K 复制），本机没有做。

**7.3 降档是"一降到底"的**：一旦 WGC 超时降到 DXGI/GDI，本会话不会再自动升回 WGC
（`reinit_capture` 只重建当前级）。取舍是「不怕再卡」换「GDI 更吃 CPU」；要不要做带计数的升回，请拍板。

**7.4 dup 门禁是 `ratchet[stale]`**：本轮 `ratio=0.014862 cap=15642 headroom=143 blocks=10`，
`input_digest` 从基线 `c0739e081dac` 变成 `db1a9be7997b`（代码变了），门禁按设计不报警但要
`--update-baseline` 才重新钉住。任务书不许改 `dup_baseline.json`，所以我没动；headroom=143 属黄色
（<200），下一批开工前应抽一次公共段。

**7.5 负载下的假红**：我并发跑了第二次 ctest 和一条 3 分钟 WGC 会话，`host_parent_gone` 与
`all_suites` 各红过一次；机器静下来后单跑连过 3 轮、`nycdesk_tests.exe` 直接跑 642/642。
全量 ctest 在静机上两次 68/68。报告里两个数都给，别只挑绿的那个。

**7.6 没跑的东西**：Flutter（`flutter analyze`/`test`）、Android、Go 信令本轮都没碰
（`git diff --stat` 不含 `apps/`、`server/`、`protocol/`），所以也没跑。

**7.7 A7 在本分支上于 400 kbps 下是红的，等 NYCD-132**：脚本整轮实测见 §5② ——
`host_slow_loop dur_us=1317918 pump_us=1314219`，慢在**同步写**，而不是采集。
`fix/recovery-and-nonblocking-write`（未合入 main）已经把 `Send` 换成 `SendSome` 并把"写不动就断链"
删掉，合进来之后同一轮应当是绿的；如果合完还红，那就轮到采集侧了 —— 这正是这只表存在的意义。

## 8. 验证数字（静机，逐项）

| 项 | 结果 |
|---|---|
| MinGW 构建（`cmake -DCMAKE_BUILD_TYPE=Debug -DNYCDESK_WERROR=ON`，Ninja，`D:/CapyData/build/nycd134-mingw`） | 0 告警 |
| MinGW ctest | **68/68**（原 67 + 新增 `host_tick_span`），两次全量：76.75 s / 59.35 s |
| MSVC 构建（`tools/build/build_win_media.sh`，`/W4 /WX`） | **零告警** |
| MSVC ctest `-E local_input` | **27/27**，两次 |
| MSVC ctest 不带 `-E` | **28/28** |
| 门禁 `python tools/ci/runall.py` | **10/10 PASS**（dup 见 §7.4、boundary 148/0、common_sync common=66 win=65 missing=0、contract 29、scancode 102、secret 780/0、trustpin 447/0、authgate 40/40、metrics reuse=0.6943 dup=0.014862、rules_guard 50 keys 0 changed） |
| 门禁自测 `runall.py --selftest` | **44/44 DETECTED -> OK** |
| 真机 WGC 会话 | 3 轮 × 180 s，`loop_span` p99 ≤ 64 ms、max ≤ 118 ms（§4） |
