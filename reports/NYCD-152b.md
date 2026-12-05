# NYCD-152b 首帧永不出来：组帧器把大关键帧判死 + IDR 请求闭环 + `6000.0 fps` 读数

## Outcome

分支 `fix/NYCD-152b-first-frame-assembly`（基于 `124b3f01`，本地提交，未 push、未开 PR）。
真机 **DEFERRED**（没碰手机；客户端 logcat 由 Captain 取）。验收判据在 §7。

现场（用户在新包 `124b3f01` 上实测，客户端 logcat + 宿主日志两路对齐）：宿主每个 IDR 都发出去了
（`video_keyframe frame_id=0 bytes=131508`、`forced_idr=19`、`unfulfilled=0`），客户端
`drops_keyframe=183 / drop_timeout=212 / frames=61 / 首帧永远 none / size=unreported`。
**帧到了、关键帧死了、解码器因此从未吐出一帧。**

### 根因（一条链，三个环都在客户端）

1. **判死用的是"片间静默 > 120 ms"——那是在猜链路。** `VideoFrameAssembler` 的 120 ms 是从
   native `frame_assembler.hpp` 的**局域网**口径搬来的，中间改成"还在这收"之后仍然按**本端时钟**
   算片间间隙。中继 RTT 869 ms、6 Mbps 时，一颗 131 KB 的关键帧自己就要 175 ms 传完，
   片间跨过 120 ms 是**正常**的。于是每一个 IDR 都被判死（宿主的 19 颗、客户端的 183 次关键帧丢弃），
   而小 P 帧（1 片）当场成帧 —— 正好是现场 `frames=61` 全是 P 帧的形状。
2. **判死又触发重新请求**：`onKeyframeDropped → keyframe_request`，宿主立刻回一颗同样大的 IDR，
   再被同一判据判死 —— 自激励。客户端 84 秒发了 59 次、宿主 `forced_idr=19`。
3. **重问节律没有退避**：解码闸门每丢一个 delta 就调一次 `whileWaitingForIdr`（30 次/秒），
   闸门按固定 1 s 放行；首帧兜底（NYCD-152 加的 `FirstFrameWatchdog`）也是固定 1 s。两条路叠加
   就是"每秒往一条已经拥塞的链路里再塞一颗大 IDR"。

### 修法（无开关）

| 环 | 改法（`file:line`） |
|---|---|
| 判死 | `VideoFrameAssembler.prune`（`apps/android/app/src/main/java/com/nycdesk/app/media/VideoFrameAssembler.kt:159`）只认两条**事实**：①**对端已经完整发过一个更晚的 `frame_id`**（水位线 `highestCompletedFrameId`）—— 有序链路上，更晚的帧都齐了，说明这一帧缺的片永远不会再来；②超过 `maxFrameAgeMs` 绝对年龄。`timeoutMs` 与 `lastProgressMs` **删掉**（不再有"片间静默"这一维）。 |
| 重问 | `KeyframeResync.whileWaitingForIdr`（`media/KeyframeResync.kt`）：第一次立刻要，之后 1s→2s→4s→8s→**封顶 10s** 退避；`RESTART_IDLE_MS=20s` 没人来问才复位（必须大于上限，否则每次退避都被当成新的一段等待）。丢关键帧那条路（`onKeyframeDropped`）仍是 1s 限频 —— 它现在由**水位线**触发，不再是误判。 |
| 首帧兜底 | `FirstFrameWatchdog`（`media/FirstFrameWatchdog.kt`）同一套退避（1/2/4/8/10s）；日志 `first_frame=none reason=no_output waited_ms=…`（**reason 从 `no_output_in_1s` 改成 `no_output`**：退避之后 `waited_ms` 可以是几十秒，旧文案会自相矛盾）。 |
| 读数 | `LinkRate`（`view/LinkRate.kt`）：分母改成**一秒窗口本身**（会话不满一秒才用实际跨度）。旧的 `现在 - 最早` 在"卡 2 秒后一次补齐 6 帧"时算 6/1ms = **6000 fps**，正是现场那行读数。`kbps` 用同一个分母，一起修。 |

内存上限原样保留（`maxInFlightFrames=4` / `maxInFlightBytes=8MB`），僵尸帧由绝对年龄兜住。

## 我是怎么让它红的

一次变异跑（三条判据各自退回改前形态），实测红原文：

```
aReadThreadStallBetweenFragmentsDoesNotKillTheKeyframe
  AssertionError: 片间抖动不许把关键帧判成超时 expected:<0> but was:<2>
firstKeyframeArrivesWithinOneSecondOnSecondConnectionWithJitter
  AssertionError: 二次连接的第一颗 IDR 必须在 1 秒内收齐
burstAfterAStallIsNotSixThousandFps                AssertionError: fps=6000.0
等 IDR 的重复请求按指数退避，不再每秒一次             AssertionError: 下一次间隔 2s
等 IDR 时第一次立刻要，之后的间隔只增不减             AssertionError
aSlowKeyframeOfOneHundredFortyOneFragmentsStillAssembles  收到第 7 片时不该判整帧超时 expected:<0> but was:<1>
streamFilterAndTimeout                              对端还没走过它，静默再久也不许丢 expected:<0> but was:<1>
aFrameThatTricklesForeverIsCappedByAbsoluteAge…      超过 maxFrameAge 必须丢
```

变异的具体形态（每处都跑完逐字节还原）：
* `prune` 的 `ageMs > maxFrameAgeMs` → `ageMs > 120L`（**帧活了超过 120 ms 就丢**，= 改前的实际效果）；
* `LinkRate.spanMs()` → `last - first`（改前分母）；
* `KeyframeResync.whileWaitingForIdr` 的 `interval` → 固定 `1000L`（改前节律）。

另：`burstAfterAStallIsNotSixThousandFps` 的 `fps=6000.0` 与现场读数**逐字相同**，这条读数的
根因不是"把码率当 fps 印了"（任务书写的那种），而是分母取成了两次采样之间的 1 ms。

**新增/改写的用例**（都在 `apps/android/app/src/test`）：
* `aReadThreadStallBetweenFragmentsDoesNotKillTheKeyframe`：109 片 × 2 ms，第 40 片后卡 320 ms，
  断言 `droppedTimeoutCount == 0` 且关键帧成帧。
* `firstKeyframeArrivesWithinOneSecondOnSecondConnectionWithJitter`：二次连接（新组帧器）+
  131 KB / 109 片 + 两段 300 ms 空洞 → 断言**首帧时刻 ∈ [0, 1000] ms**。
* `aFrameIsDroppedOnceThePeerMovedPastIt`：关键帧缺片、对端完整发过更晚的帧 → 判丢 + 计一次 +
  触发 `onKeyframeDropped`（"水位线越过"用例）。
* `KeyframeResyncTest.等 IDR 的重复请求按指数退避…`：84 秒黑屏请求数 ≤ 12（现场 59）。
* `FirstFrameWatchdogTest.84 秒黑屏不发几十次请求`、`到点发一次，之后按 1s 2s 4s 8s 10s 退避`。
* `LinkRateTest.burstAfterAStallIsNotSixThousandFps`：6 帧同一毫秒 → 6.0 fps、480 kbps。

## 验证数字（本树实测，2026-12-05）

| 项 | 结果 |
|---|---|
| Android `:app:testDebugUnitTest --rerun-tasks` | **820 通过 / 0 失败 / 2 跳过**（基线 814+2，本批 +6） |
| MinGW ctest `build/ci/common-mingw-debug` | **78/78 passed / 90.60s**（机器空闲、无并发） |
| MSVC `/W4 /WX` 构建 + ctest `build/win_media` | 构建 **0 告警**；ctest **32/32 passed / 105.00s**。必须 `CMAKE_BUILD_PARALLEL_LEVEL=1`：`=2` 在本机（提交时 27.5G/36G）报 `fatal error C1060: 编译器堆空间不足` |
| `gen.py --check` | 12 file(s) up to date（schema_rev=23, messages=51, errors=31） |
| `runall.py` | **10/10 PASS**；dup `ratio=0.01443` cap `17596` headroom **+669**，`input_digest=687813fe9372`（已 `--update-baseline`）；metrics `reuse=0.6965`（min 0.6） |
| `runall.py --selftest` | **44/44 DETECTED -> OK** |

### 关于本轮的 native 假红（如实记录）

跑三端时我一度让**两条 ctest 同时**在跑（一条 `all_suites` + 一条全量），机器立刻把三条
wall-clock 预算断言打成红：

```
candidate_race_lan_wins_when_both_reachable        CHECK 失败: result.elapsed_ms < 300
candidate_race_wan_starts_after_stagger_…          CHECK 失败: wan_start <= 600 / elapsed_ms < 1000
file_transfer_limited   [limited-criterion] iter_period_p95_us idle=16565 load=82958 budget=60993
host_parent_gone        (Failed，与上一条 ctest 的宿主实例抢时序)
```

四条**单跑全过**（`file_transfer_limited` Passed 34.22s、`host_parent_gone` Passed 0.35s；
`candidate_race` 两条在单跑 78/78 里通过），全量单跑的最终数字见上表。
它们是**负载假红**，不是本批回归 —— 本批一行 native 代码都没动。规则沉淀：**ctest 一次只许跑一条**，
`all_suites` 自己就把 78 条塞进一个进程，再加一条外部 ctest 就必然撞计时预算。

## 7. 真机验收 DEFERRED（用户自己点）

1. **二次连接**：连上 → 断开 → 立刻再连。判据：**1 秒内出画面**；`画面 …fps` 读数不再出现
   数千的值（正常应是 1–30 之间）；详情里 `drop 超时=` 不再随大帧增长（关键帧成帧后它应停在
   个位数且不再涨）。
2. **抖动**：在手机与宿主之间制造一次网络卡顿（切飞行模式 2 秒再开）。判据：恢复后 1 秒内画面回来；
   logcat 里 `keyframe_request sent reason=dropped` 的次数**不再每秒一次**（退避后最多 1、3、7、15…秒）。
3. **黑屏兜底**：若 1 秒仍无画面，logcat 必须出现 `first_frame=none reason=no_output waited_ms=…`
   且**相邻两条的间隔逐次翻倍**（1s→3s→7s→15s）。把整行发回来。

## Needs

1. 真机三步（§7）由用户点；本线程仍不碰手机。
2. `面板 `drop 超时=` 这个标签沿用了旧名字（判据已经不是"超时"）。改名会打断现场 grep，
   所以只改了实现与文档；若 Captain 要改名，一行的事（`VideoDiagText` + `MainActivity`）。

## Cost

一条设备线程，墙钟约 50 分钟；Android 全量 ×2、变异 ×1、单类快跑 ×5、native 重跑 ×2。

## Lesson

1. **判据里的"超时"必须是关于对端的事实，不是关于本端时钟的猜测。** 120 ms 静默判据在局域网上
   等价于"对端不发了"，在 4G/中继上看的是**本端读线程有没有卡**（现场 `6000.0 fps` 就是卡顿的痕迹）。
   有序链路上真正能证明"这帧死了"的只有一条：对端已经完整发过更晚的帧。
2. **一条错误的判据会把补救动作变成放大器。** 判死 → 要 IDR → 再判死，84 秒 59 次。
   凡是"检测到故障就发一个大包"的路径，必须先证明检测本身不会误报。
3. **读数错的时候，先算一算它是不是在复述另一个真实事件。** `6000 fps` 不是"拿错字段"，
   它是"6 帧在同一毫秒里被处理完"的忠实复述 —— 那件事本身就是现场最值钱的一条证据（读线程卡顿）。
