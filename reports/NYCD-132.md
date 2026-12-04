# NYCD-132 恢复后 10 秒内升到 6400 kbps + 发送不再阻塞会话 Tick

分支 `fix/recovery-and-nonblocking-write`，代码 head **`6e179a2b`**（其后只有本报告这一次 docs 提交；本地提交，未 push；
已合并 main 的 `21ffc7c4` 与 `c6de2374`，后者只带来 `tools/ci/{dup_baseline,rules.lock}.json`）。
全部数字都是本机实测，命令与日志目录写在每节里。**没有验证过的写「未验证」**（§6）。

## 0. 结论

**A（升档）**：链路放开后目标码率回到 6400 kbps 的时间，main 是 **26.4 s**
（三次基线 26.4 / 28 / 31 s），本分支三次 e2e 是 **4.3 s / 7 s / 8 s**；
放开后 30 秒内降档簇 **0**（三次都是 0）。10 秒预算由 e2e 的 A2b 钉住，红实验见 §5 R1。
「放开后不许抖」是这条提速必须重新证明的性质：一次升档现在一步跨 2–4 倍，
走得快不等于可以走过头，所以 A2c 单独盯着它。

**B（发送）**：400 kbps 限速 20 秒的窗口里，会话 Tick 从 **16 条 ≥100 ms 慢拍**
（最长 1311 ms、累计 18.8 s/100 s、单次写最长 1311 ms）降到 **0 条慢拍**
（每秒 p90 中位 0.01 ms、全局最长 6.26 ms、单次写最长 0.6 ms）；
反馈样本端到端时延 p90 从 **668.6 ms** 降到 **2.8 ms**（max 1180 → 6.0 ms）。

两件事的共同根因是同一个词：**同步**。升档旧口径每次都等够 3 秒、每次只动一维；
发送旧实现每次都把整块数据写完才回，写不动就判链路死。两处都改成了「一拍只做这一拍能做的量，
剩下的下一拍再说」，代价是必须显式回答"那么什么时候该动、什么时候该判死"——§2、§3 就是那两个答案。

## 1. 改了什么

| 位置 | 改动 | 为什么 |
|---|---|---|
| `native/common/src/media/adaptive_rate.cpp:60-71` | `kImproveHoldMs` 3000→1000；新增 `kHeadroomSamples=2`、`kHeadroomGapMs=5000` | 判据从「等时间」改成「等证据」 |
| `adaptive_rate.cpp:261` `Improve` | 一次升档事件 = 分辨率+1、帧率+1、码率×2（受 `peer_peak×80%` 与 `--bitrate` 夹） | 从地板到 6400 只要 2 次变化（改前 10 次） |
| `adaptive_rate.cpp:314-362` `OnFeedback` | 连续 2 个**无拥塞证据**样本算一次事件；空档 >5 s 重数；降档仍清空证据 | 见 §2.2（90% 闸门被实测推翻） |
| `native/common/include/nycdesk/media/adaptive_rate.hpp:196-200` | 新增 `headroom_streak_`、`last_feedback_ms_` 及注释 | 契约写在头文件里 |
| `native/common/src/session/host_runner.cpp:489-511` | 一次跳幅 >25% 时，重配摊成 ≤+25% 的台阶逐个 `Configure` | 见 §2.3（编码器实测） |
| `native/common/include/nycdesk/transport/net.hpp:77` | 新增纯虚 `Socket::SendSome(data, *sent)` 与 5 条契约 | 热循环要"写一部分、报告字节数" |
| `native/common/src/transport/net_socket.cpp:74-113` | `HandleSocket::SendSome`：`wait(writable,0)` + 最多 16 轮 `send()`；would-block → Ok(部分) | 不再等写完 |
| `native/win_media/tls_schannel_stream.hpp:230-272` | 记录级 `out_pending_` + `EncryptLocked`/`FlushPendingLocked`/`WriteSomeLocked` | TLS 记录不能被截成两半（截了整条流错位） |
| `native/linux_media/tls_openssl.cpp:128-160` | OpenSSL `WriteSome` + `DrainOutgoingOnce` | 同一条契约；**本机无 Linux 工具链，未编译**（§6.1） |
| `native/common/src/transport/channel.cpp:263` `FlushLocked` | 每拍只写这一拍能写的量，写 0 字节是正常状态；`tx_stalled_`/`tx_stall_ms` 只做诊断 | 慢链路不该把 Tick 拖住 |
| `channel.cpp:134-138` `Tick` | **删掉「写失败 ⇒ 链路死」**；存活只由心跳静默（rx 无字节 ≥ heartbeat×miss）与读侧硬错误判定 | 400 kbps 上一次写会堵 1.25 s，好链路被自己写堵这件事杀掉 |
| `channel.cpp:148-158` | 心跳改成进发送队列的 4 字节零帧 | 直接写会和"写一部分"打架，4 字节截成 2 字节就错位 |
| `channel.cpp:290-300` | `messages_sent` 只在**整条消息**写完时增加（`msg_ends_` 队首越过 `tx_offset_`） | 半条消息记成已发，故障时看不出丢了多少 |
| `host_runner.cpp:3197-3215` | 每拍记 `session.Pump()` 时长（上界 131072）；`host_slow_tick` 增加 `blocked_us`（这一拍花在写 socket 上的时间） | 慢拍必须能归因到"写"还是"别的" |
| `host_runner.cpp:3349` | `host_tick` 增加 `wall_us` | 让验收窗口按墙钟划，而不是按日志行号（§4.2） |
| `tests/native/channel_test.cpp:194/232/264/457` | 4 条新用例：写不动不断链且不丢、半写保序不丢、半条消息不算已发、写错误不断链 | §5 有逐条红证据 |
| `tests/native/fake_socket.hpp:75,164-170` | 假 socket 支持 `SendSome`/`SetSendBudget`/`RefillSendBudget` | 半写必须有可注入的用具 |
| `tests/native/adaptive_rate_test.cpp:208-310` | 3 条改写 + 5 条新增（含 `..._floor_reaches_6400_within_ten_seconds`） | 同上 |
| `tools/test/e2e/video_congestion_e2e.sh` | `RECOVERY_BUDGET` 40→10；A2 改断 target；A1b 改量客户端实收；A5 按墙钟划窗口；新增 A2c/A5c/A6 | §4 |
| `tools/test/e2e/throttle_proxy.py` | 打印 `throttle rate_kbps=<n> wall_us=<us>` | 给 A2c/A5/A6 一个可对齐的时间锚点 |

## 2. A：恢复提速

### 2.1 表一 升档时间线（t = 链路放开那一刻算起，秒）

| 事件 | main（before3） | 本分支（after5） | 红实验 R1：码率 ×2 改回 +25% |
|---|---|---|---|
| 降档到的地板（放开前） | 1700 kbps / 10 fps / 960 宽 | 同左 | 同左 |
| 第 1 次升档 | +2.23 resolution 960→1080，目标仍 1700 | **+2.29** 960→1080 且 1700→**3400** | +1.35 960→1080，1700→2125 |
| 第 2 次 | +5.26 fps 10→15 | **+4.30** 15→30 且 3400→**6400** | +3.35 fps 15→30，2125→2656 |
| 第 3 次 | +8.30 fps 15→30 | — | +5.36 →3320 |
| 第 4–7 次 | +11.3 / +14.4 / +17.4 / +20.4（+25% 逐档：2125→2656→3320→4150） | — | +7.37→4150 |
| 第 8–9 次 | +23.4 →5187、**+26.44 →6400** | — | +9.38→5187、+11.39→6400 |
| **到 6400 用时** | **26.4 s** | **4.3 s** | **11.4 s**（预算 10 s → A2b 红） |
| 放开后 30 s 降档簇 | 3 | 0 | 0 |

口径：`report` 出自 `host.log` 的 `adaptive step=` 行，t 取自它之前最近一条 `fb_rx wall_us` 与
`proxy.log` 的 `throttle rate_kbps=0 wall_us`。脚本 `~/.capy/work/nycd-132/tables.py`。

### 2.2 根因：慢在「次数」，不是慢在「判据太保守」

旧口径 `Improve()` 每次只走一维、且 `now - last_change >= 3000 ms`。从地板
（1700 / 10fps / 960）回到满档要 10 次变化（分辨率 1 次、帧率 2 次、码率 7 档 ×1.25），
3 秒一档就是 30 秒——实测 26.4 / 28 / 31 秒，与之吻合。**所以 39 秒不是一个阈值调错，是 10 次乘 3 秒。**

新口径把两件事一起换掉：一次事件里每维各上一档（次数 10→2），判据从"等 3 秒"换成
"连续 2 个无拥塞证据的样本"（时间→证据）。

**这里有一处我改了任务书的口径，必须报 Captain 知道**：任务书写的是"实收 ≥ 目标×0.9 且无拥塞证据"，
第一版就是这么实现的，实测**它自己把恢复拖到 14 秒**（after2：目标 1700，逐秒实收
1206 / 1514 / 1675 / 1446 / 1483 / 1600 kbps，凑不齐"连续 2 个 ≥1530"）。原因是内容便宜时编码器填不满目标
（1080 宽降到 960、10 fps 的 VBR），而 `feedback_gate.hpp` 头注释 2026-12-03 那段早就记过同一条教训：
**「实测码率低」不是拥塞证据**。所以按 0.9 判定等于把已经写进仓库的判断反着用一遍。
改成只看 `feedback_gate` 的结论（有 loss / 有在途积压才算证据）后，同一条链路 2 个样本就能升一档。
「2 个连续样本」这个要求本身没动，动的只是"什么叫有余量"。

红证据（§4 E2）：把 90% 闸门放回去，`adaptive_rate_low_measured_rate_still_counts_as_headroom` 精确变红。

### 2.3 一次跳到位，编码器跟不上：重配要摊成台阶

目标可以一步 ×2，**编码器的均值不行**。同一台机器、同一份画面（`desk-scaled`），四个单跑实验
（客户端上报实收，取最后 30 秒均值）：

| 做法 | 稳定后实发 |
|---|---|
| main：39 秒逐档 +25% | 5231 / 5288 kbps |
| 一次 Configure 跳到 6400 | 3402 / 3364 kbps（目标的 53%） |
| 跳到 6400，中间只插一次 Configure | 4271 kbps |
| 跳到 6400，按 ≤+25% 逐个 Configure（同一拍内） | **5246 kbps** |
| 把两次 Configure 拉开 8 秒 | 3400 kbps（没有改善） |

结论：驱动吃的是"每一档都真的配一次"，不是"隔多久配"。所以 `apply_adaptive`（`host_runner.cpp:489-511`）
在跳幅 >25% 时把同一组台阶在同一拍里走完，**不加任何等待**——慢的仍然是"等"，不是"配"。
机制（驱动只接受有界的每次步进）是这 4 次实验推出来的，**没有驱动文档佐证**，见 §6.3。

## 3. B：发送不再阻塞 Tick

### 3.1 表二 Tick 阻塞分布

| 指标 | main（before3） | 本分支（after5） | 红实验 R2：`SendSome` 改回阻塞 |
|---|---|---|---|
| `host_slow_tick`（≥100 ms）条数 | 16 | **0** | 16 |
| 单拍最长 | 1311 ms | **6.26 ms** | 1313 ms |
| 慢拍累计 | 18.78 s / 100 s | 0 | 18.67 s / 100 s |
| 每秒 p90 的中位数 | 见注 | **0.01 ms** | 见注 |
| 单次写 socket 最长（`tx_blocked_max_us`） | 1311 ms | **0.6 ms** | 1313 ms |
| 慢拍里由写造成的条数（`blocked_us`≥50 ms） | 16 | **0** | 16 |
| 反馈端到端 p90 / max | 668.6 ms / 1180 ms | **2.8 ms / 6.0 ms** | 606 ms / 1190 ms |

注：main 的 `host_tick` 行不打 `tick_p50/p90/max`（这套字段是本次新增的），所以那两格只有"慢拍条数"
与"单次写最长"可比。400 kbps 限速窗口 = 20 s，即 e2e 的 A5 窗口。

### 3.2 根因：一次同步写 + 一条错误的判死判据

旧 `FlushLocked` 调 `socket_->Send(all)`：`Send` 在阻塞套接字上会一直写到内核收下为止
（默认最长等 30 秒，`net_socket.cpp` 的 `kDefaultSendTimeoutMs`）。
400 kbps 上一帧 30–60 KB 要 0.6–1.2 秒，这段时间整个会话循环（读反馈、发心跳、抓帧调度）都停着。
更糟的是 `Channel::Tick` 把"写不完/写失败"当成**链路死**：`FlushLocked` 一返回非 Ok 就
`LinkLostLocked`（心跳那次直接写也一样），于是把一条完好的链路连着发送缓冲一起丢掉。

修法分两层，缺一不可：
1. **写这一层**：`SendSome` 只写这一拍能写的量（`net_socket.cpp:74`），TLS 层按**记录**为单位保序
   （`tls_schannel_stream.hpp:230`，半条记录留在 `out_pending_`，下一次先把它写完）；
2. **判死这一层**：把它删掉。`.cpp` 里现在有一句注释说明"写侧只提供两个事实：写了多少、卡了多久"，
   死活只由"对端还发不发光字节"（心跳静默）决定。任务书要求"从根上解决、删掉相关代码"，
   对应的测试也一起删了/改成了反向断言（`channel_write_error_does_not_kill_link`）。

为什么不能只改第 1 层：如果写仍然判死，那么"这一次没写完"依旧会断开链路 —— 半写与判死是同一件事的两面。

### 3.3 一个没有预料到的现象：7 秒慢拍不是写造成的

after2 那一轮出现过一条 `host_slow_tick dur_us=7009854`，一度怀疑是 `select` 之后 `send` 仍然阻塞。
证据否定了这个假设：

- 该拍 `txbuf_before=3672 txbuf_after=3672`，`tx_blocked_us` 前后都是 1951513（**一个微秒都没涨**），
  同窗口 `tx_blocked_max_us=2363 µs`；
- 同一时刻 `video_stall silent_ms=9050 level=wgc` + `video_gap resumed_at_frame=203 silent_ms=9453`；
- 代理在 19.4 / 20.4 / … / 24.5 s 逐秒转发了 6 个反馈样本（`fwd dir=up` 各 192 字节），
  宿主直到 24.5 s 才一拍读完 —— **循环那 7 秒根本没在跑**。

所以它是采集层（WGC）让整个进程停了 7 秒，恢复后 6 条样本挤在一拍里被读完，看起来像"写堵住了读"。
这件事直接催生了 A5c（§4.2）：慢拍必须能归因，否则两种慢拍在日志里长得一模一样。
**这条慢拍仍然会让 A5b / A6 红**（它确实破了 200 ms 的验收），所以 after2 那一轮如实记为 FAIL，见 §6.2。

## 4. e2e 判据的四处改动（含我自己的两处口径变化）

### 4.1 A1b：量客户端实收，不量宿主编码器产出

宿主的 `video_live kbps` 是**编码器这一秒产出的量**。限速 400 kbps 时它照样 1365–1662 kbps
（after2 实测），而客户端只收到 263–397 kbps。旧 A1b 拿它断言"链路压住了发送"，
断的是编码器填不满目标的自我满足 —— 改后同一段数据的均值是 348 / 352 kbps。
窗口同时从"限速生效那一刻"起算（改前把 8000 kbps 的启动 burst 算进来，实测 2484 kbps 恒红）。

### 4.2 A5：按墙钟划窗口

旧实现按"放开那一刻的 `video_live` 行数"划窗口，会与宿主最后一次 flush 抢拍 ——
after2 那条 7 秒慢拍就是这样被漏在窗口之外、A5 假绿。现在 `host_tick` 带 `wall_us`，
窗口用 `proxy.log` 的 `throttle rate_kbps=<n> wall_us` / `rate_kbps=0 wall_us` 夹。

### 4.3 A5c（新增）：慢拍归因

`host_slow_tick` 现在带 `blocked_us` = 这一拍花在 `SendSome` 上的时间。断言：限速窗口内的慢拍里，
**由写造成的必须 0 条**（阈值 50 ms）。这条才是"发送不再阻塞 Tick"的直接判据：
R2 红实验里 16 条慢拍全部命中它（单拍写 1313 ms），本分支 0 条（单拍写最长 0.6 ms）。

### 4.4 A2：断 target 而不是断实收

同一次二进制两次跑，实收版本一次 28 s 过、一次 31 s 过，而稳态实发在 3.9–6.8 Mbps 之间抖。
target 是产品自己决定的数，不受编码器码控噪声影响；实发速率另行如实报告（§2.3 表），不作为恢复判据。

## 5. 红证据：每条新断言怎么红过

设备：同一棵树，只改动被验的那一处，重编后跑 `nycdesk_tests.exe --filter=<前缀>` 或整轮 e2e。
输出原文在 `~/.capy/work/nycd-132/red/E*.txt`。

| 编号 | 我怎么让它红的 | 观察到什么 |
|---|---|---|
| E1 | `kHeadroomSamples` 2→1（`adaptive_rate.cpp:62`） | 7 条用例红，含 `adaptive_rate_upgrade_needs_two_headroom_samples`、`..._headroom_streak_breaks_after_a_gap`；25 条里失败 7 条 |
| E2 | 把被删的「实收 ≥ 目标×90%」闸门放回 `OnFeedback` | **精确 1 条**：`adaptive_rate_low_measured_rate_still_counts_as_headroom`（2 处断言） |
| E3 | 码率 ×2 改回 `*125/100`（旧口径 +25%） | 8 条红，含 `adaptive_rate_floor_reaches_6400_within_ten_seconds` |
| E4 | `Tick` 里写失败重新 `LinkLostLocked` | **精确 1 条**：`channel_write_error_does_not_kill_link`（4 处断言） |
| E5 | 写出任意字节就把排队消息全记成已发 | **精确 1 条**：`channel_partial_message_is_not_counted_as_sent` |
| E6 | 这一拍没写完的尾巴直接丢掉（旧行为） | 3 条红：`channel_write_stall_keeps_link_open_and_loses_nothing`（5 处）、`channel_partial_writes_preserve_order_and_loses_nothing`（11 处）、`..._partial_message_is_not_counted_as_sent` |
| E7 | 去掉「空档 >5 s 就重数」 | **精确 1 条**：`adaptive_rate_headroom_streak_breaks_after_a_gap`（3 处） |
| R1 | 码率 ×2 → +25%（`adaptive_rate.cpp:289`），重编 win_media 跑整轮 e2e | **A2b 红**：`回到满档用了 14s / 预算 10s`（时间线见 §2.1；其余 12 条断言仍绿，说明这条预算真的在咬这一件事） |
| R2 | `HandleSocket::SendSome` 改回 `Send(data)`（阻塞语义），重编跑整轮 e2e | **A5b/A5c/A6a 红**：慢拍 16 条、全部由写造成（单拍写 1312699 µs）、单拍最长 1312826 µs、反馈 p90 1075 ms；A5a 仍绿（p90 55 µs）——说明只看 p90 会漏掉这类故障，A5b/A5c 是必要的 |

### 5.1 e2e 那几条断言的"坏输入"（每条都得有能变红的输入）

e2e 的断言都是 awk 算出来的数，对它们单独做一次"喂坏输入必须红"，用的是 after5 的日志副本
（`~/.capy/work/nycd-132/mut/`，`~/.capy/work/nycd-132/tables.py` 同一个窗口锚点）：

| 断言 | 坏输入 | 结果 |
|---|---|---|
| A1a（限速窗口 fps ≤ 12） | 反证跑：`--rate-kbps 0 --expect clean`，不限速时窗口均值 fps ≥ 25 | 见 §6 末行的对照跑 |
| A1b（客户端实收 ≤ 1.6×限速） | 把窗口内每个 `recv_bytes` ×4 | 352 → **1408 kbps**，红 |
| A2a/A2b（≤10 s 回到满档） | R1：码率 ×2 改回 +25% | 14 s，**A2b 红** |
| A2c（放开后降档簇 ≤ 2） | 往放开后 5/8/11 s 各插一条 `reason=loss` | 簇 **3**，红 |
| A5a/A5b（p90 ≤ 50 ms、max ≤ 200 ms） | R2：`SendSome` 改回阻塞 | 单拍 **1313 ms**，红 |
| A5c（慢拍里由写造成的 0 条） | R2 → 16 条；另插一条 `blocked_us=880000` 的慢拍 | 16 条 / **100 条**，红 |
| A6a（反馈 p90 ≤ 100 ms） | R2 | p90 **1075 ms**，红 |

## 6. 验证（本分支最终树）

| 项 | 命令 | 结果 |
|---|---|---|
| MinGW 单测 | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **67/67 passed**（`nycdesk_tests` 648 例 0 失败、0 断言失败） |
| MSVC 全量 | `bash tools/build/build_win_media.sh`（`/W4 /WX`） | **零告警，PASS** |
| MSVC ctest | `ctest --test-dir build/win_media -E local_input` | **27/27 passed**（全量 28 条里 `local_input` 在并行跑时偶发失败，单跑 0.03 s 通过；本轮三次全量里两过一败，属既有的共享桌面/顺序 flake，与本次改动无关——本次不碰输入） |
| 门禁 | `python tools/ci/runall.py`（Linux 补课之后再跑一次） | **10/10 PASS**；dup `ratio=0.014555`（阈值 0.03）`cap=15710` `headroom=467`（新用例吃掉了约 190 token 余量，仍 > 200 的黄线），`input_digest=891736e8b739`（基线 `c0739e081dac` → 门禁判 `ratchet[stale]` 不报警；基线由 Captain 刷，我没有动 `dup_baseline.json`） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |
| e2e（绿） | `bash tools/test/e2e/video_congestion_e2e.sh --work .../after4` | **RESULT: PASS**（13 条断言，恢复 7 s，抖动 0，tick p90 8 µs/max 4858 µs，反馈 p90 3.3 ms） |
| e2e（绿） | 同上 `--work .../after5` | **RESULT: PASS**（恢复 8 s，抖动 0，tick p90 7 µs/max 3906 µs，反馈 p90 0.3 ms） |
| e2e（反证） | `--rate-kbps 0 --expect clean --receive-sec 50` | **RESULT: PASS**：不限速时窗口均值 fps **29.31**、`video_live` kbps **7930.8**，全程 0 次降档（升档没有走过头） |

e2e 跑的是 `build/win_media/nycdesk_{host,client}.exe`（MSVC `/W4 /WX` 那棵树）。
没有跑 Flutter / Android / Go：本次没有碰 `apps/` 与 `server/`，`git diff --stat` 可核。
最后一次合并 main 之后只多了 `tools/ci/{dup_baseline,rules.lock}.json`（
`git diff --name-only 75f2699b HEAD -- native tests apps server protocol` 为空），
所以上表的构建与测试数字对最终树仍然成立；门禁是全量重跑的。

## 7. 未验证 / 风险（逐条给原因）

**7.1 Linux 侧（已补，见 §10）**：第一版 `tls_openssl.cpp` 是"没编译过"的状态，Captain 在 WSL 里
编出了两件事——`OpenSslClient` 少一个 `WriteSome`（抽象类，编不过），以及我原来"把推不完的尾巴
塞回 mem BIO"的顺序错误（BIO 只能尾部追加，塞回去的尾巴会排到后面的记录之后，流当场错位）。
两处都已修，并在 WSL 里跑绿（§10）。这一条现在不再是"未验证"。

**7.2 采集层能让整个进程停 7 秒（after2）**：证据见 §3.3。它不在本任务范围里，但意味着
"tick max ≤ 200 ms"这条验收在这台机器上偶尔会因采集层而红。目前的处理是**如实红、并靠 A5c 归因**
把它与"写造成的慢拍"分开，不是把它排除出窗口。要不要单独立项查 WGC 那条，请 Captain 定。

**7.3 编码器台阶的机制是推断的**：§2.3 的四个实验（每次单跑）能证明"走台阶比跳到位稳"，但不能证明
驱动为什么如此。如果将来换编码器/驱动，"≤+25% 台阶"这条经验可能失效——它的失败形态是**实发偏低**
（3.4 Mbps 而不是 5.2），不会报错。`video_live kbps` 与客户端实收的差值能看出来。

**7.4 `peer_peak×80%` 会把目标长期钉在失败点**：既有语义（不是我加的）。它和"×2 升档"叠加之后，
一次在 4000 附近的失败会让目标长期停在 3200 而不是回到 6400。本次 e2e 里没有触发
（放开后 30 s 内 0 次降档），但用户侧"限速一阵之后再放开"的场景可能会遇到。

**7.5 A1b/A2 的口径是我改的**：理由写在 §4.1 / §4.4，都是"原口径量错了对象"。
如果 Captain 认为应保留原口径，需要另找一条能区分"链路压住"与"编码器填不满"的判据。

## 8. 待拍板

1. **删掉「实收 ≥ 目标×90%」升档闸门**（§2.2）。依据是它与 `feedback_gate.hpp` 2026-12-03 的既有结论
   冲突、且实测让恢复从 4.3 s 变成 14 s。这是对任务书原话的偏离，需要 Captain 明示。
2. **A2 用 target 判恢复、A1b 用客户端实收**（§4.1/§4.4）——两处都是"原口径量错对象"，需要追认。
3. ~~Linux 侧谁来编译验证~~ —— 已由 Captain 在 WSL 里验出两处问题并在 §10 修完跑绿，这条结案。
4. **dup 基线是否更新**（`runall.py --update-baseline`，会把 `input_digest=d42578873324` /
   `ratio=0.014374` 记成新记录）。按任务书我没动它，现在门禁对旧基线判 stale。

## 9. 复现命令

```bash
# 单测 / 构建
cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug
ctest --test-dir ../build/ci/common-mingw-debug -E local_input
bash tools/build/build_win_media.sh && ctest --test-dir build/win_media

# 端到端（100 秒一轮：20 秒 400 kbps 限速后放开）
bash tools/test/e2e/video_congestion_e2e.sh --work ~/.capy/work/nycd-132/after5

# 两张表
python ~/.capy/work/nycd-132/tables.py ~/.capy/work/nycd-132/after5
```

## 10. Linux 侧（OpenSSL）的补课

### 10.1 编不过的两件事

1. **`OpenSslClient` 少一个 `WriteSome`**：`TlsProvider : public TlsStream`，所以 TlsProvider 的实现
   也必须转发 `WriteSome`。第一版只在 `OpenSslStream` 上实现了，Windows 侧是另一份实现，
   所以 MSVC 全绿也看不出来（这正是"标了未验证"的那一条，标对了）。
   修法：`native/linux_media/tls_openssl.cpp` 的 `OpenSslClient` 里加一行转发。
2. **出站顺序错误（真 bug，用例当场抓到）**：`DrainOutgoingOnce` 从 mem BIO 读一段、
   发掉一部分、把尾巴**塞回 BIO 尾部**。mem BIO 只能尾部追加，BIO 里一旦排着后面的记录
   （连续 `SSL_write` 必然产生多条），塞回去的尾巴就排到了它们后面 —— 流错位，对端解密直接 `IoError`。
   Windows 侧没这个问题：Schannel 那边本来就是记录级 `out_pending_` FIFO。
   修法：Linux 侧照同一条设计加 `out_pending_`：出站先推 FIFO，FIFO 空了才从 BIO 取下一段，
   推不完的尾巴进 FIFO；`WriteSome` 在 FIFO 或 BIO 还有积压时返回 `Ok(0)`（不收新明文，
   顺序与内存都有界）；阻塞路径 `FlushOutgoing` 先清 FIFO 再走 BIO。

### 10.2 新用例：`tls_openssl_write_some_through_a_slow_peer`

`native/linux_media/tests/tls_openssl_test.cpp`：4 MB 穿过一条**每次只肯吃 4 KB** 的连接
（`CappedSendSocket` 包一层，而不是调小 SO_SNDBUF —— 上限必须确定，否则用例会随内核调优漂移）。

断言：累计 `written == 4 MB`、**一次都不返回错误**、`zero_rounds > 0`（"塞不下就 Ok(0)"这条路真的走到）、
服务端逐字节收齐 4 MB 且内容逐字节对得上（错位会在这里红）。

红证据（R4）：把"尾巴进 FIFO"改回"塞回 BIO"，同一条用例立刻红：

```
write_some calls=7 written=32768 zero_rounds=4
FAIL CHECK_EQ: first_error == Status::Ok，实际 5（IoError）
FAIL CHECK_EQ: written_total == kTotal，实际 32768
server_bytes=0 drain=5
FAIL CHECK_EQ: server_drain == Status::Ok，实际 5
FAIL CHECK_EQ: server_bytes == kTotal，实际 0
```

### 10.3 WSL 里的验证（Ubuntu-22.04，g++ 11.4，openh264 私有前缀）

```
export PKG_CONFIG_PATH=$HOME/oh264/usr/lib/x86_64-linux-gnu/pkgconfig
export CPATH=$HOME/oh264/usr/include LIBRARY_PATH=$HOME/oh264/usr/lib/x86_64-linux-gnu
export LD_LIBRARY_PATH=$HOME/oh264/usr/lib/x86_64-linux-gnu     # 不加这个 tls 用例连启动都失败
cd native/linux_media && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release   -DNYCDESK_LINUX_MEDIA=ON -DNYCDESK_LINUX_CAPTURE=ON && cmake --build build -j 8
cd build && xvfb-run -a ctest
```

| 项 | 结果 |
|---|---|
| 编译 `linux_media_tests` + `linux_media_capture_tests` | 通过（0 error） |
| `ctest -R tls_openssl` | **5/5 用例通过**（含新用例；`write_some calls=1021 written=4194304 zero_rounds=765`、`server_bytes=4194304`） |
| `xvfb-run -a ctest` 全量 | **14/14 passed** |
| 不带 Xvfb 直接 ctest | 10/14（`x11_capture` / `xtest` / `media_engine` / 聚合套件失败，`media_engine` 是"抓到全黑帧"）。**加 Xvfb 后全绿**：这四条要 X display，与本次改动无关 |

### 10.4 一处已知的有界延迟（记录，不在本次改）

`Channel::FlushLocked` 在没有字节要发时会直接返回，不会调用 `SendSome`。所以 TLS 层
`out_pending_` 里那截尾巴（最多一条记录的量）要等下一个消息或下一个心跳才被推出去，
上限是 `heartbeat_ms`（1 秒），视频路径上是下一帧（≤33 ms）。要消掉它得让 `Tick` 在空闲时也拨一次
`SendSome`（空 span），那要动 Windows 侧并重跑 A/B，本次不做。
