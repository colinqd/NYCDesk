# NYCD-129：反馈通路不被视频饿死

分支 `fix/feedback-lane`（base `main @ ced575c1`，本地提交，**未 push、未开 PR**）。
head sha = **626a2e8d**。

---

## 0. 结论先说：**任务前提有一条被实测推翻**

**反馈样本没有被饿死。** 400 kbps 限速下客户端发出 29 个 `adaptive` 样本、
宿主收到并处理 **29 个**，一个不丢，速率 **1.0 个/秒**（要求 ≥ 0.5）。

NYCD-128 §3.4 那个"40 秒只到 2 个、0.05 个/秒"是**数日志行数的产物**：

```c
// host_runner.cpp 的忽略分支
if (gate.ignore) {
  if (!feedback_skip_reported) {          // ← 一段连续的忽略只打一行
    feedback_skip_reported = true;
    std::printf("adaptive sample_ignored ...");
```

`grep -c '^adaptive '` 数出来是 2，其中一条还是 `adaptive step=`。所以"2 个样本"
不是观测结果，是去重后剩下的行数。本线程给两侧各加了**每样本一行**
（客户端 `fb_tx`、宿主 `fb_rx`，都带墙钟微秒），才数得出真实条数。

**真正让降档不发生的是判据，不是遥测**（详见 §2）。三选一的归因是 **(b) 宿主侧读到得太晚**，
但样本一条不少，只是迟到 —— 见下面这张表。

---

## 1. 三列时刻表（核心证据）

仪器：宿主与客户端是同一台机器上的两个进程，三条日志各自有墙钟微秒
（`WallUs()`，新加在 `clock.hpp`，理由写在头注释里：进程内的 `MonotonicUs` 各有各的原点，
跨进程对时间轴只能用墙钟）。代理是通路上唯一"在中间"的证据源，它记下每一块上行字节
转给宿主的时刻。

- `t_tx`：客户端把 `video_feedback` 交给 Channel 的时刻（`fb_tx`）
- `t_fwd`：限速代理把它转给宿主 socket 的时刻（`fwd dir=up`）
- `t_rx`：宿主在 `SetVideoFeedbackHandler` 里处理它的时刻（`fb_rx`）

### 1.1 改前（`main` 的发送路径，400 kbps 限速，29 个样本）

| n | 客户端发出 (ms) | 代理转给宿主 (ms) | 宿主处理 (ms) | 客户端→代理 | 代理→宿主 | 端到端 | 宿主 rx 队列 |
|---|---|---|---|---|---|---|---|
| 0 | 0 | -0 | 698 | -0.1 ms | 698.6 ms | 698.4 ms | 1 |
| 1 | 1009 | 1009 | 2001 | -0.1 ms | 992.1 ms | 992.0 ms | 0 |
| 2 | 2010 | 2010 | 2010 | -0.1 ms | 0.3 ms | 0.2 ms | 0 |
| 3 | 3024 | 3024 | 3306 | -0.1 ms | 281.7 ms | 281.6 ms | 0 |
| 4 | 4036 | 4036 | 4297 | -0.1 ms | 261.1 ms | 261.1 ms | 0 |
| 5 | 5037 | 5037 | 5605 | -0.1 ms | 567.8 ms | 567.7 ms | 1 |
| 6 | 6039 | 6039 | 6922 | -0.1 ms | 883.2 ms | 883.2 ms | 1 |
| 7 | 7052 | 7052 | 8232 | -0.1 ms | 1180.2 ms | 1180.1 ms | 2 |
| 8 | 8062 | 8062 | 8232 | -0.1 ms | 169.7 ms | 169.6 ms | 1 |
| 9 | 9072 | 9072 | 9542 | -0.1 ms | 469.8 ms | 469.8 ms | 0 |
| 10 | 10085 | 10085 | 10862 | -0.1 ms | 776.7 ms | 776.6 ms | 1 |
| 11 | 11098 | 11097 | 12174 | -0.1 ms | 1076.8 ms | 1076.7 ms | 3 |

29 个样本的端到端（tx→rx）：**min 0.2 ms / 中位 0.6 ms / p90 992 ms / max 1180 ms**。

### 1.2 这张表能回答什么

| 假设 | 判据 | 实测 | 结论 |
|---|---|---|---|
| **(a) 客户端发不出去** | 客户端写 socket 的阻塞时长、发送队列深度、`send_rejected` | 30 秒累计阻塞 **4.5 ms**、单次最大 **216 µs**、队列 166–172 B、`send_rejected=0`；`客户端→代理`列恒 **-0.1 ms**（负值是 Python 时钟 15.6 ms 量化的偏差） | **否** |
| **(c) Nagle/合包延迟** | 客户端交出去 → 代理收到 | 恒≈0 ms；延迟全部落在"代理→宿主"列 | **否** |
| **(b) 宿主侧读到得太晚** | "代理→宿主"列 + `host_slow_tick` | 0.3–1180 ms 全在这一段；`host_slow_tick dur_us=1247600 txbuf_before=4896` —— 一拍 `Tick` 阻塞 **1.25 s** 而只写 **4.9 KB** | **是** |

宿主 30 秒里 `tx_blocked_us` 累计 **12.7 s**，单次最长 **1.28 s**。采样点落在"某一帧正被
同步写进 socket"的那一拍时，反馈就等一整帧的时延；落在空闲的那一拍时是 0.3 ms。
**所以中位数是 0.6 ms 而 p90 是 992 ms** —— 总样本率没掉（1.0 个/秒），但一半以上的样本迟到
几百毫秒，且两个样本会挤进同一拍（表里 n=7/n=8、n=4/n=5 就是同一拍，`rx_queue` 也在 1–3 之间）。

---

## 2. 根因：证据链结构性为 0（这才是"降档从不发生"的原因）

宿主侧三条降档证据在旧路径上**全都是 0，且是结构性的**：

| 证据 | 为什么恒为 0 |
|---|---|
| `lost_frames`（客户端序号跳空） | 链路是 TCP，不丢包只变慢；慢帧不是序号跳空。客户端 `frames_total` 涨、`lost` 恒 0 |
| `queue_messages`（通道发送队列 ≥2 条） | 采样点在 `Tick()` **之后**，而 `Tick` 已经把整个发送缓冲**同步写完并清零**。29/29 个样本 `queue=0` |
| `dropped_stale_in_window`（因积压丢帧） | 同上：它读的是同一个恒为 0 的计数器，29 秒里只丢了 0–1 帧 |

于是 `GateFeedback` 永远返回 `evidence=0`，`AdaptiveRateController::Degrade` 的第一句
`if (last_evidence_ == 0) return false;` 直接短路。**目标全程 8000，一次 `adaptive step=` 都没有。**

**为什么以前没碰到**：NYCD-128 把"没有 `adaptive step=`"归因到"样本没到"，而样本其实是到的
（§1）。它同时把 `blocked_ms` 接进 `feedback_gate` 试过一次，实测该值为 0（因为
`SendEncodedFrame` 只是入队、真正的写在 `Tick` 里），于是删掉了那条线 —— 结论"不是阻塞"
是对的，但**"阻塞"本身是真的**，只是发生在 `Tick` 里，量在 `ChannelStats::tx_blocked_us`（本线程新增）。

---

## 3. 修法

三处，都是"把已经存在的事实变成可观测、可判定的"：

### 3.1 视频接入分级队列

- 新头 `native/common/include/nycdesk/transport/message_sink.hpp`：把 `SendClass` 与
  `MessageSink` 从 `send_queue.hpp` 抽出来（`send_queue.hpp` 要 include `channel.hpp`，
  两者放一起就是循环包含）；`Channel` 现在实现 `MessageSink`（一条 TCP 流没有"道"，
  `Send` 就是顺序入队）。
- `media::SendEncodedFrame` 的形参从 `Channel&` 改成 `MessageSink&`，逐分片 `SendClass::Video`。
- `host_runner`：桌面与摄像头视频改为 `SendEncodedFrame(send_queue, ...)`，接进**已有的**视频道。
  在途字节由 `SendQueue` 按 `channel_queue_budget_ms`（链路 50 ms）夹住，积压落在视频道上。

### 3.2 积压预算与判据

- `kVideoBacklogBudgetMs = 250`、`kVideoBacklogUnknownRateBytes = 512 KB`
  （`host_runner.cpp` 匿名命名空间，理由写在那里）：视频道积压超过"链路 250 ms 的量"就
  不再收新帧（最新帧优先，与既有语义一致）。
- 折算用**主控端回报的实收速率**，不用 `SendQueue` 自己的速率估计。原因有实测：那份估计要
  速率采样窗口（8×250 ms）攒满才有效，而饱和时会话循环一次阻塞一帧、采样被拉稀，估计迟迟不收敛。
  同一套参数下"收敛了"就降一次档、"没收敛"就**一次都没有**（本线程 §5 表里 `adaptive_degrade=0`
  那两次就是它）。实收速率是主控端当场数出来的字节数，与我们的发送节奏无关，而且它正是控制器
  "降多少"用的同一个数。
- `feedback_gate`：发送侧证据从"通道消息条数 ≥2"（恒 0）换成"在途积压折成毫秒 ≥ 250"
  （`kBacklogEvidenceMs`，与 `kVideoBacklogBudgetMs` 同一个数，理由写在常量注释里）；
  结果结构改成 `evidence` + `evidence_kind`（`loss` / `backlog`），不再把两种单位取最大值。
- 被**忽略**的样本不再推进"上一拍发到哪一帧"的水位：否则同一拍读到的两个样本里第二个差分恒为 0、
  必被判 `rx_idle`（改前 29 个里丢掉 2 个）。

### 3.3 未动的东西

- **协议未动**：`schema_rev` 仍为 22，`python protocol/codegen/gen.py --check` → 12 个文件最新
  （messages=49、errors=31）。没有加字段，没有加消息，没有升版本；老客户端/老宿主的行为逐字节不变
  （不接分级队列的对端走 `Channel::Send`，与改前同一条路径）。
- 没有新增任何环境变量或开关。
- 没碰 `dup_baseline.json`、`rules.lock.json`、`reports/stage-b-metrics.md`（后者被 `metrics` 门禁
  重新生成过，已还原，理由见 §6）。

---

## 4. 修改前后样本率

| 状态 | 客户端发出 | 宿主收到并处理 | 样本率 | 宿主 `adaptive step=` |
|---|---|---|---|---|
| 改前（`main` 直写通道） | 29 | **29** | **1.0 个/秒** | **0** |
| 改后（视频走分级队列） | 19–20 / 20 s | 19–20 | **0.95–1.0 个/秒** | **3–4** |

> 0.05 个/秒那个数字是错的，两端都是 1.0 个/秒。改后样本率不变（本来就没丢），
  变的是**宿主能不能从样本里读出拥塞**。

---

## 5. A4：真拥塞下的自适应（红 / 绿）

`tools/test/e2e/video_congestion_e2e.sh` 新增四条：

| 断言 | 判据 |
|---|---|
| `A4a-feedback-rate` | 限速窗口内宿主收到的样本 ≥ 0.5 个/秒（`fb_rx` 计数 ÷ `--release-at`） |
| `A4b-degrade-happened` | 限速窗口内 `adaptive step= ... reason=loss` ≥ 1 条 |
| `A4c-ladder-order` | 降档顺序的 rank 单调不减（码率 0 → 帧率 1 → 分辨率 2）且至少出现码率 |
| `A4d-ladder-recovers` | 放开后有 `reason=recover` 步，且最后一帧 `target_fps=30`、`target_kbps ≥ 6400` |

**A4c 只断言顺序、不要求三档都走到**：控制器只降到够用的那一档（"降档只认拥塞证据"），
要求三档必然出现等于要求它过度降档，那种断言会在"降到帧率就够"的场合假红。

### 5.1 绿（默认参数：400 kbps、20 s 放开、100 s 会话）

```
throttle window: 14 行均值 fps=1.92 kbps=430.4（限速 400 kbps，上限 640）
diagnostics: adaptive_degrade=4 video_stale_dropped=0
PASS A1a-fps-collapse / A1b-kbps-pinned
final: target_kbps=6400 width_target=1080
recovery: 39s（预算 40s）
PASS A2a-recovered / A2b-recovery-budget
PASS A4a-feedback-rate 限速窗口内宿主收到 19 个反馈样本（0.95 个/秒，要求 >= 0.5）
PASS A4b-degrade-happened 限速窗口内降档步数=4（要求 >= 1）
degrade ladder: bitrate=1 fps=1 resolution=1 顺序正确=1
PASS A4c-ladder-order
PASS A4d-ladder-recovers 放开后升档步数=9、最后一帧 target_fps=30、target_kbps=6400
PASS A3-whole-frame
RESULT: PASS expect=congestion
```

宿主的降档序列（`host.log`，逐条）：

```
adaptive step=bitrate from=8000 to=1700 reason=loss measured_kbps=96
adaptive floor=1700 reason=resolution_floor
adaptive step=fps from=30 to=15 reason=loss measured_kbps=515
adaptive step=fps from=15 to=10 reason=loss measured_kbps=426
adaptive step=resolution from=0 to=960 reason=loss measured_kbps=472
...  放开后 ----
adaptive step=resolution from=960 to=1080 reason=recover
adaptive step=fps from=10 to=15 reason=recover
adaptive step=fps from=15 to=30 reason=recover
adaptive step=bitrate from=1700 to=2125 ... 到 6400 reason=recover
```

### 5.2 红（把视频的发送口改回直写 `*channel`，逐字复刻改前状态，重新构建后跑同一脚本）

```
diagnostics: adaptive_degrade=0 video_stale_dropped=0
PASS A4a-feedback-rate 限速窗口内宿主收到 19 个反馈样本（0.95 个/秒，要求 >= 0.5）
FAIL A4b-degrade-happened 限速窗口内降档步数=0（要求 >= 1）
degrade ladder: bitrate=0 fps=0 resolution=0
FAIL A4c-ladder-order
FAIL A4d-ladder-recovers 放开后升档步数=0
RESULT: FAIL (3 条断言没通过)
```

**这条红最有说服力**：`A4a` 在坏掉的状态下**仍然 PASS**（样本 0.95 个/秒照旧到达），
红的只有证据链那三条 —— 它同时证明了"不是遥测被饿死"和"A4 真的在检查东西"。

（红证据的前置：改完**先重新构建**再跑。NYCD-128 §2.4 踩过两次"构建失败/被跳过、脚本照跑
旧二进制"的假绿，本次两次构建都有 `PASS：win_media 构建成功，零告警` 那一行。）

---

## 6. 单独上报：第二个缺陷 —— 真降档之后，升回太慢

这不是反馈通路的问题，按任务书要求**分开报**。

- 实测：从地板（1700 kbps / 10 fps / 960 宽）放开链路后，回到 6400 kbps / 30 fps / 1080
  用了 **39 s**（另一次 45 s 窗口没跑完，`recovery: -1`）。
- 原因：`AdaptiveRateController::Improve` 是"每 `kImproveHoldMs=3000` 秒动**一档**、
  每档 +25%"。从 1700 爬到 6400 要 6 档（18 s），加上分辨率 1 档、帧率 2 档（9 s），
  再加放开后仍有几拍带拥塞证据（TCP/管道里那 2–3 秒的积压要等排空）≈ **39 s**。
- **NYCD-128 报告里的"放开后 4 秒恢复"是"根本没降过档"的假象**：目标一直是 8000，
  没有东西需要升回来，所以报表上"恢复 4 s"。
- A2b 的预算正好是 `RECOVERY_BUDGET=40` s，现在**卡在边缘**（39 s 过、45 s 不过）。

我**没有**动 `kImproveHoldMs`、`kImproveStepPercent`、`RECOVERY_BUDGET` 任何一个：
改升档策略是产品判断（升快会来回抖，`kImproveHoldMs` 就是为反振荡定的），按规矩交 Captain 拍。
两条可选路子：

1. 升档跟着"链路已经证明能承载"的证据走：无证据且 `measured ≥ target` 时允许一次跨多档
   （实测放开后首拍 `measured_kbps` 就 >= 1800，而目标才 1700）。风险是振荡，要有反振证据。
2. 只把 A2b 的预算改成实测值（例如 60 s）并在报告里写明依据。**这属于放宽阈值，需要拍板。**

---

## 7. 剩下没修的：反馈样本的**时延**还在

改后单样本端到端仍是 min 0.2 ms / 中位 0.3 ms / p90 615 ms / max **1207 ms**。
验收条（≥0.5 个/秒）满足，但**时延没修好**，根因与 §1.2 同一条：

`Channel::FlushLocked` 一次 `socket_->Send(整块)`，而 `HandleSocket::Send` 是**全量或错误**
（`net.hpp` 的四条契约之一，改它要动 `channel_stalled_peer_bounds_queue_and_drops_unsent`
那条既有语义：现在"对端不读 → Tick 返回 Timeout → 判链路死"）。实测一次 `Tick` 阻塞
1.25 s 而只写了 **4.9 KB** —— 说明阻塞发生在"等内核发送缓冲腾地方"，与我们自己的队列深度无关，
所以**把在途字节夹小并不能消除它**（本次修复的也不包含这一项）。

要真正消掉，只有两条路，都需要拍板：

1. 给 `Socket` 加一个"写一部分并报告写了几字节"的方法（`SendSome`），
   `FlushLocked` 改写一部分就返回、剩下的下一拍继续 —— 保字节顺序、不破坏帧完整性；
   代价：`Tick` 不再因为"写不出去"判链路死，改由心跳超时判（那条既有测试与语义要改）。
2. 独立的写线程（`Tick` 的写与读分到两个线程），代价是破坏 `Channel` 的单所有者线程模型。

---

## 8. 验证数字（本轮实测，`626a2e8d`）

| 检查 | 命令 | 结果 |
|---|---|---|
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **66/66 通过** |
| MSVC 构建 | `bash tools/build/build_win_media.sh` | 零告警（`/W4 /WX`） |
| MSVC ctest | `ctest --test-dir build/win_media` | **28/28 通过** |
| 门禁 | `python tools/ci/runall.py` | **10/10 通过** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED → OK** |
| dup | 同上输出 | ratio=**0.014352** / cap=15583 / headroom=**673** / tokens 14910/1038868 / `input_digest=a9acc268973a`（基线 `904fbcae9503`，**代码变了故不可比**，门禁判 stale 不报警） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 个文件最新（schema_rev=22、messages=49、errors=31） |
| 拥塞 e2e（绿） | `bash tools/test/e2e/video_congestion_e2e.sh` | `RESULT: PASS`，A1/A2/A3/A4a-A4d 全过 |
| 拥塞 e2e（红） | 把视频改回 `*channel` 重构建后同一条命令 | `RESULT: FAIL`，A4b/A4c/A4d 红、A4a 仍绿 |

dup 余量 **673**（大于黄色线 200）。基线没刷新（本线程不碰 `dup_baseline.json`），
**下一步该由合并者跑 `python tools/ci/dupinspect.py --update-baseline`（或 runall 提示的那条）
把本次 digest 写成新记录**。

---

## 9. 复现命令

```bash
# 绿：400 kbps、20 s 后放开、100 s 会话（默认参数）
bash tools/test/e2e/video_congestion_e2e.sh

# 看三列时刻表
grep '^fb_tx ' ~/.capy/work/nycd-129/e2e-A4-green2/client.log | head    # 客户端发出
grep 'fwd dir=up' ~/.capy/work/nycd-129/e2e-A4-green2/proxy.log | head  # 代理转发
grep '^fb_rx ' ~/.capy/work/nycd-129/e2e-A4-green2/host.log | head      # 宿主处理
#  表本身：python ~/.capy/work/nycd-129/fb_table.py <work 目录的 Windows 路径>

# 看降档是否发生（改前是 0 条，改后是 4 条）
grep '^adaptive step=.* reason=loss' ~/.capy/work/nycd-129/e2e-A4-green2/host.log | wc -l

# 看会话循环被谁堵住（改前每秒 1 次、每次 ~1.25 s）
grep 'host_slow_tick\|host_tick' ~/.capy/work/nycd-129/e2e-A4-green2/host.log | head

# 造红：把 host_runner 里两处 SendEncodedFrame(send_queue, ...) 改回 *channel，
#      重新构建，再跑同一条命令 → A4b/A4c/A4d 红，A4a 仍绿
```

---

## 10. 改动文件清单

**产品代码**

- `native/common/include/nycdesk/transport/message_sink.hpp`（新）：`SendClass` + `MessageSink`
- `native/common/include/nycdesk/transport/channel.hpp`：`Channel : MessageSink`；
  `ChannelStats` 加 `tx_blocked_us` / `tx_blocked_max_us` / `tx_flushes`（写 socket 这一跳的阻塞时长）
- `native/common/src/transport/channel.cpp`：`FlushLocked` 量阻塞时长
- `native/common/include/nycdesk/transport/send_queue.hpp`：只留 include（类型搬走）
- `native/common/include/nycdesk/media/video_wire.hpp` + `src/media/video_wire.cpp`：
  `SendEncodedFrame(MessageSink&, ...)`，逐分片 `SendClass::Video`
- `native/common/include/nycdesk/media/feedback_gate.hpp` + `src/media/feedback_gate.cpp`：
  证据改成 `evidence` + `evidence_kind`，接收 `video_backlog_ms`，删掉恒 0 的队列判据
- `native/common/src/session/host_runner.cpp`：SendQueue 提前声明、视频/摄像头接入、
  `VideoBacklogLimit` / `VideoBacklogMs`、`fb_rx` 诊断行、`host_tick` / `host_slow_tick`、
  水位只在被接受的样本上推进
- `native/common/src/session/client_runner.cpp`：`fb_tx` 诊断行（每样本一行 + 发送状态）
- `native/common/include/nycdesk/common/clock.hpp` + `src/clock.cpp`：`WallUs()`

**测试与工具**

- `tests/native/feedback_gate_test.cpp`：积压证据的三条用例（阈值 249/250、静止态屏蔽、
  与 `lost` 同时出现时以 `loss` 定性）
- `tests/native/loss_injection_test.cpp`：跟随字段改名
- `tools/test/e2e/throttle_proxy.py`：上行转发每块一行墙钟（三列时刻表的中间一列）
- `tools/test/e2e/video_congestion_e2e.sh`：A4a–A4d 四条断言；默认参数
  `RELEASE_AT 12→20`、`RECEIVE_SEC 42→100`（要留够"降档 + 升回"两段都能观测的窗口，
  理由：真降档之后升回要 39 s，见 §6）

**未改**（按任务书禁区）：`dup_baseline.json`、`rules.lock.json`、`reports/stage-b-metrics.md`、
用户主工作区 `D:\MyProg\NYCDesk`、运行中的宿主（端口 7812）。

---

## 11. 没做到的 / 留给下一批

| 项 | 状态 | 原因 |
|---|---|---|
| 反馈样本的**时延**（max 1.2 s） | **未修** | 阻塞在 `socket_->Send` 等内核缓冲，与在途字节数无关；要改 `Socket` 契约或独立写线程，两者都要拍板（§7） |
| 真降档后**升回 39 s** | **未改** | `kImproveHoldMs`/`+25%` 是反振荡纪律，改它属产品判断，交 Captain（§6） |
| dup 基线刷新 | **未做，交合并者** | `dup_baseline.json` 是跨线程共享状态，本线程不动；本次 digest `a9acc268973a`、余量 673 |
| A2 的 `RECOVERY_BUDGET=40` | **未动** | 实测恢复 39 s，卡在边缘。放宽阈值要拍板，不自己改（§6） |
| `metrics` 门禁重写 `stage-b-metrics.md` | **已还原** | 它把 `native/common` 从 167 文件/28187 行改成 168/28323（本线程新增一个头文件），属门禁自产；按"不许手改"还原，下次跑门禁自然刷新 |
