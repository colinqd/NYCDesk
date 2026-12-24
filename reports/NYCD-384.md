# NYCD-384：NYCD-353 剩余 P2/P3（Android）

## Outcome

逐条核对 NYCD-353 Findings 表（基于 main `08cdc0301`，含 #153/#163/#168 与后续批次 1/3 的修复）：**F-04、F-06、F-07、F-08、F-10 已修**（批次 1/3：`e4ab81efd` / `a3e6c25ce`），**F-11 已不存在**（`files/FmActions.kt` + `files/FmPageController.kt` 已在 `75b0dbde2` 删除）；本次只修仍未修的 **F-09、F-12、F-13**，并全部带「先红后绿」用例。

### Findings 逐条状态

| 编号 | 级别 | 状态 | 证据 / 本次处置 |
|---|---|---|---|
| F-04 | P2 | 已修（a3e6c25ce） | `FileChannelTransport.kt:117-132` 统一 deadline（TCP connect / TLS 握手 / 读 ready 共用 `timeoutMs`）、握手前把 raw socket 存进可 close 字段；用例 `FileChannelTransportTest.kt:319`（silentServerTimesOut）、`:363`（closeInterruptsHandshake）。 |
| F-06 | P2 | 已修（a3e6c25ce） | `AndroidClipboardBackend.kt:62-66` `close()` 摘监听器、`write()` 同步推进序号并吞自写回调；`ClipboardChannel.kt:244-263` `suppressNextChange`；`MainActivityClipboardFiles.kt:127-141` `detachClipboard()` 停并 join poller、`close()` 通道；`MainActivitySession.kt:837` / `MainActivity.kt:1703` 收尾与销毁调用。用例 `ClipboardChannelTest.kt:167,196,210`。 |
| F-07 | P2 | 已修（a3e6c25ce） | `MainActivityClipboardFiles.kt:220-320` `beginFileChannel()` 递增代次并 close 旧 transport、`onClosed` 只在仍是当前通道时回退；`SwitchingFileTransport.kt:38-42` 按 transport 身份回退；`closeSessionResources()` 调 `closeFileChannel()`。用例 `SwitchingFileTransportTest.kt:79`。 |
| F-08 | P2 | 已修（a3e6c25ce） | `ClipboardChannel.kt:331-372` 接收侧校验 `total`/累计/块越界/中途变 total/未收齐，超限回 `CLIPBOARD_TOO_LARGE` 并 reset；FILES 条数上限。用例 `ClipboardChannelTest.kt:238-326`。 |
| F-09 | P2 | **未修→本次修** | `HostSession.kt:129-135,190-235` accept 线程不再同步 `serve()`：accept 后交给带并发上限（8）的 worker 做 TLS+SRP 握手；认证通过后才 CAS 占单会话槽（`:254-257`，占不到回 `SESSION_BUSY`）；`stop()` 关闭全部在途握手 socket（`:194`）；收尾抽成 `cleanupSession()`（`:316-331`，会话槽释放放 finally）；`HostTls.kt:49-51` backlog 1→8。用例 `HostSessionTest.kt:106`（慢握手 + 第二主控端）、`:128`（已有会话第二条被拒）。 |
| F-10 | P2 | 已修（a3e6c25ce 等） | 四项缺口均已补：`ClipboardChannelTest.kt:167` 异步序号假后端（`FakeClipboardBackend.kt:37-53`）；`ServerControllerTest.kt:203,230,255` stop-during-start；`FileChannelTransportTest.kt:319,363` soTimeout/close 打断握手 + `:439` 空 pin 禁文件通道；`ConnectIntentPrefillTest.kt` 覆盖 ConnectFormController 的 debug/release 策略。 |
| F-11 | P3 | 已不存在（75b0dbde2） | `files/FmActions.kt`、`files/FmPageController.kt` 已删；`rg "FmActions\|FmPageController" apps/android/app/src` 只剩 `view/FmActions.kt` 与注释。 |
| F-12 | P3 | **未修→本次修** | `MainActivity.kt:426-428` `fileIo` 改为命名守护线程工厂 `nycdesk-file-io`；`MainActivity.kt:1727` `onDestroy` 增加 `fileIo.shutdownNow()`。用例 `MainActivityExecutorsTest.kt:16`（源码扫描，先红后绿）。 |
| F-13 | P3 | **未修→本次修** | `SessionClient.kt:60,63-69,242-252` `pending` 上限 256、超限丢最旧并计 `pendingDropped`；`SessionClient.kt:533-541,680,696-720` 新增 `onPush` 回调，`lock_state/input_ack/camera_state/audio_state/host_audio_state` 就地消费（判据对齐 native `protocol_dispatch.hpp`），回调未装时退回 `pending`；`MainActivityClipboardFiles.kt:45-46` 接线；`SessionInfoText.kt:51-52,131-134` + `MainActivityDock.kt:1043` 把「回显队列」丢弃数写进信息面板诊断行。用例 `SessionPendingQueueTest.kt:26,53,74` + `SessionInfoTextTest.kt` 新增 1 条。 |

### 根因

- **F-09**：accept 循环在唯一线程里同步 `serve(client)`，而 `serve` 先做最长 10s 的 TLS 握手再跑整场会话；监听 backlog 只有 1。未认证连接只要连上不发 ClientHello 就能把 accept 线程按 `handshakeTimeoutMs` 卡住，后续合法主控端全被堵在 backlog 外。以前没暴露是因为单测只连一条客户端，没有「慢握手 + 第二客户端」的并发用例。
- **F-12**：`fileIo` 用 `Executors.newSingleThreadExecutor()` 默认非守护、无命名线程，且 `onDestroy` 只关了 `inputExecutor`；Activity 重建/退出就泄漏一条非守护线程。没有测试盯 `onDestroy` 的收尾清单。
- **F-13**：`pending` 是 `ArrayDeque` 无上限，且 `lock_state/input_ack/camera_state/audio_state/host_audio_state` 五条推送仍走回显队列；echo 线程正常时会被消费，但队列本身没有硬上限与丢弃计数，诊断面板也看不到。判据散在 `RemoteControlInbound` 与 native 两处，Android 侧没有「推送就地消费」的入口。

### 红 → 绿证据

- 反例探针（旧 main 代码 + 新用例/探针，`RedProbeTest` + `HostSessionTest` 新两条）**5 条全红**：
  - `F-13 pending 无上限`：期望 `{"n":44}` 实得 `{"n":0}`（旧 `pending` 无上限，300 条全留）；
  - `F-13 推送仍进 pending`：`readEcho()` 返回了 `lock_state`（旧实现不就地消费）；
  - `F-12 fileIo 非守护且不收`：源码无 `isDaemon` / `shutdownNow`；
  - `HostSessionTest` 两条均 `SocketTimeoutException`（慢握手堵住第二个主控端 / 已有会话时第二条连接超时）。
- 恢复修复后：`HostSessionTest` 17/17、`MainActivityExecutorsTest` 1/1、`SessionPendingQueueTest` 3/3、`SessionInfoTextTest` 15/15 全绿；全量 `:app:testDebugUnitTest --rerun-tasks` **1767 tests / 0 failures / 0 errors / 3 skipped**（基线 1760，新增 7 条）。

### 验证数字（最终树）

| 项 | 结果 |
|---|---|
| `./gradlew :app:testDebugUnitTest --rerun-tasks` | BUILD SUCCESSFUL；**1767 tests / 0 failures / 0 errors / 3 skipped**（基线 1760） |
| `python tools/ci/runall.py --gate-lines` | **GATES 12/12 PASS**；dup `29619/2002836` ratio `0.014789` cap `30043` **headroom 424** `input_digest=aac379daf436`；boundary violations=0（android 18270/18400，余量 130；win_media 16588/16600；linux_media 7975/15100）；docs_drift 0/39 |
| `python tools/ci/runall.py --selftest` | **82/82 DETECTED -> OK** |
| `python protocol/codegen/gen.py --check` | **94 file(s) up to date**（schema_rev=35, messages=82, errors=53） |
| `python tools/ci/docs_drift.py` | **0 drift(s) in 0 file(s), 39 file(s) checked** |
| `ruff check tools/ci` | All checks passed |
| `bash tools/lint/run_kotlin_lint.sh` | detekt baseline 255 = 棘轮 255，0 新告警；ktlint 0 违规 |

注：任务书写的 11/11、72/72 是 #178 合入前的数字；main 现为 12 道门禁 / 82 条 selftest（`docs_drift` 为第 12 道）。

### 未验证 / 后续

- 真机未复验：F-09 的「同网段慢握手攻击」与 F-13 的推送就地消费只在 JVM 单测/跨端 `HostSessionTest` 验证；Android 上 `SSLServerSocket` 并发 accept 的真机行为未实跑。
- F-12 的 `fileIo` 收尾是源码扫描断言（JVM 单测建不出真 MainActivity），未在真机/Instrumentation 上观察线程退出。
- 无 native 改动，未跑 native 构建/ctest。
- 按 Captain 12-24 指示：本 PR 不自行合并，等 Captain 建整合分支跑一次全量 CI 再合 main。

### 人审（Capy 自动评审额度用尽，按 `skills/review-pr`）

- 读了：`HostSession.kt` / `HostTls.kt` / `SessionClient.kt` / `MainActivity.kt` / `MainActivityClipboardFiles.kt` / `MainActivityDock.kt` / `SessionInfoText.kt` / `RemoteControlAck.kt` 全文与 diff，以及新增/修改的 4 个测试文件。
- 发现并已修（`14f4dd87`）：
  1. `HostSession` 收尾里 `sessionSlot.set(false)` 不在 finally —— 收尾任一步（`writer.join` / `input.releaseAll`）抛异常会让会话槽永远占用，之后所有主控端收到 `SESSION_BUSY`。已抽 `cleanupSession()` 并把释放放 finally。
  2. `HostSessionTest` 的 `elapsed < 2500ms` 断言依赖机器快慢；`outcome is Ok` 已足够证明慢握手不阻塞（旧代码在 `connect()` 就超时）。已删该断言。
- 其余检查项（身份护栏、异常分类、协议兼容、资源成对、门禁/基线未放宽、文档与代码一致）无 finding。
- 未覆盖：真机行为、`MainActivity` 其余 1.7k 行、媒体编解码层（不在本次改动范围）。

## PR

- **colinqd/NYCDesk#182** `https://github.com/colinqd/NYCDesk/pull/182`（base `main`，head `fix/NYCD-384-android-p2p3`）
  - 代码提交 `8ff18a01` + 人审修补 `14f4dd87`；本报告随后提交。
  - Capy 自动评审额度用尽，按 `skills/review-pr` 做人审并回帖。

## Needs

无阻塞。

## Cost

单线程；约 70 分钟；工具往返约 50 次；临时目录 `D:\tmp\NYCD-384\` 已清理。

## Lesson

- 并发 accept 的修复不能只把 `serve()` 丢进线程：单会话状态（`clientSocket`/`sessionOpen`/`frames`/`input`）是共享的，必须显式用会话槽守住，否则第二条连接会把第一条的收尾状态打掉。判据要同时钉「慢握手不阻塞第二条」和「已有会话时第二条被明确拒绝」两侧。
- 「推送」与「回显」共用 `pending` 时，队列上限与就地消费要一起做：只加上限会静默丢控制状态，只做就地消费则握手期间到达的推送会丢——回调未装时退回 `pending` 是两者之间的桥。
- 重命名/拆分被 detekt baseline 钉住的函数会改变 baseline 签名（本次 `handshake` 改回原名并把 `proofM2` 并入 `Hello`，避免动 baseline）；改完先跑 `run_kotlin_lint.sh`，别等 CI。
