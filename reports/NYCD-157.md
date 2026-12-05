# NYCD-157 同网段却走中继：可达性优先选路 + 首帧启动时延

- 分支：`fix/NYCD-157-direct-path`（基线 `5ae5227b`，logcat/宿主/中继三方日志同一现场）
- 范围：只在 `apps/android` 与 `reports/` 内改动；未动 native、未动协议、未碰手机。

## 0. 结论先说

| 项 | 改前 | 改后 |
|---|---|---|
| 同网段可直连 + 有中继授权 | **走中继**（RTT 869 ms） | **走直连**（RTT ~2 ms），票据留作后备 |
| 直连不通 | 不适用（根本不试直连） | 回落中继，并留一行 `path=direct→relay reason=…` |
| 界面链路读数 | `TLSv1.3 · 中继（服务器转发字节…）` | 同上 + `· 直连 192.168.110.228:7812 不通（SocketTimeoutException）`；状态条写 `192.168.110.228:7812 直连失败 → 100.27.204.28:8443（中继）` |
| 首帧预算（现场读数，模型） | 4504 ms（超 3 s） | 178 ms（局域网 2 ms RTT） |
| 起步时关键帧 | 等宿主 GOP（现场晚 1.1 s 才发出） | 会话建好即刻要一颗，同一秒内合并 |
| 会话 TCP 收发缓冲 | 默认（~64 KiB 窗） | connect 前请求 1 MiB |

## 1. 根因（核实过，不只照抄任务书）

`MainActivity.kt:4131-4143`（基线）：`RelayPolicy.decide(requestRelayGrant(...))` 只要拿到授权就返回
`Decision.ViaRelay`，`candidatePlan` 判出的 `Route.Direct` 在这条分支里**没有任何一处被读**：

```kotlin
val relayDecision = RelayPolicy.decide(requestRelayGrant(sig, sessionId), System.currentTimeMillis())
val relayEndpoint = (relayDecision as? RelayPolicy.Decision.ViaRelay)?.endpoint
if (relayEndpoint == null && candidatePlan.relayRequired) { throw … }
sessionChannelTarget = if (relayEndpoint != null) "…（中继）" else "…"
```

为什么会这样：中继（schema_rev 16）是后加的兜底，它进场的那个提交只问"服务器给没给授权"，
而可达性探测（NYCD-144）是**之后**才有的、判据写在 `CandidateRouting` 里但只用来"决定拨哪条候选、
拨不拨得通"，从未被拿来决定"要不要走中继"。两条腿各自正确，接线处谁也没读另一条腿的结论。
为什么以前的修法没碰到它：NYCD-144/152b 修的都是"拨哪条候选""首帧为什么黑"，
没有一条用例把"探测判定 + 中继授权"放进同一个判定里 —— 计划层缺一个把两者合起来的地方。

## 2. 改了什么（file:line）

### 2.1 计划层：可达性优先（新增 `apps/android/app/src/main/java/com/nycdesk/app/net/SessionPath.kt`）

- `SessionPath.plan(candidatePlan, grant, nowMs)`：
  - 可直连 + 无授权 → `DirectFirst(relayFallback = null)`；
  - **可直连 + 有授权 → `DirectFirst(relayFallback = 票据)`**（本次修复的核心一行）；
  - 可直连 + 票据过期/残缺 → 仍 `DirectFirst`，只是**没有后备**（直连这条路成立时，一张废票不该拦住会话）；
  - 不可直连 + 有授权 → `RelayFirst`（`reason=candidate-unreachable`）；
  - 不可直连 + 无授权 → `Unreachable(relay-required-without-grant)`；
  - 不可直连 + 票据过期 → 交 `RelayPolicy.decide` 抛 `GrantExpired`（不静默换路）。
- `isConnectivityFailure(e)`：**白名单 + 双重判据**。先扫完整条 cause 链排除身份/策略类，
  再认连接层类型（`SocketTimeoutException` / `ConnectException` / `NoRouteToHostException` /
  `UnknownHostException` / `SocketException` / `SSLHandshakeException`）。
- `fallbackLine(from, to, e)`：`path=direct→relay from=… to=… reason=<类型>: <原文>`，**不含票据**。
- `unreachableMessage(plan, local)`：候选合法时复用 `CandidateRouting.unreachableMessage`（两条出路），
  候选表为空时给探测层自己的话。

### 2.2 回落执行（`net/SessionChannel.kt:135-206`）

`SessionChannel.openPlanned(plan, …)`：`DirectFirst` 先按直连拨；抛出且 `isConnectivityFailure` 为真、
且票据可用，才用同一条 `open()` 再按中继拨一次；成功后 `Opened.fallback = "192.168.110.228:7812 不通（SocketTimeoutException）"`。
`Opened` 新增 `fallback: String?`（单独字段，不拼进 `label`：一个是路由、一个是"为什么不是直连"）。
原有的 `SessionChannel.open(candidate, …, relay)` 一行未改，`SessionChannelTest` 那 4 条用例照旧钉它。

### 2.3 接线与界面（`MainActivity.kt`）

- `:4137-4160`：`SessionPath.plan(...)` + `Log.i(TAG, "path plan " + describe())` + `Unreachable` 抛人类可读那句；
- `:4339-4352`：回落之后把 `sessionChannelTarget` 写成 `候选 直连失败 → 中继（中继）`，`sessionPathNote` 记事实；
- `view/SessionInfoText.kt:36-44,118-125`：`SessionInfoState.pathNote` 追加在「链路：」那一行；
- 状态条 `sessionMeta` 那行沿用 `sessionChannelTarget`，因此也带上了"直连失败 →"。

### 2.4 首帧启动时延（最小、可论证的两处）

1. **起步就要一颗 IDR**（`MainActivity.kt:4500-4504`、`:4588-4592`）：会话建好（`startVideoDecoder`）与
   新解码器创建时都要一颗，但都走 `SessionClient.onDecoderWaitingForIdr()`——限频在 `KeyframeResync`，
   于是同一秒内"起步 / 解码器 / 闸门 / 首帧兜底"四处合并成**一条**请求，不会变成 IDR 风暴。
   现场第一颗关键帧在解码器起来后 1.09 s 才发出，那 1.09 s 只是"在等下一个 GOP"。
2. **会话 TCP 收发缓冲**（新增 `net/LinkTuning.kt`，接在 `SessionClient.openTransport` 与
   `RelayPrelude.dial` 的 **connect 之前**）：请求 1 MiB。论据：默认初始接收窗 64 KiB 量级，
   一颗 119689 B 的 IDR 要开两次窗 = 多一个 RTT；在 869 ms 的链路上那是 0.87 s，在 2 ms 的局域网上看不见。

**没做的**："首帧请求更小的 IDR" 需要 `session.keyframe_request` 带尺寸/质量提示（改 schema + 宿主编码器），
属扩协议，按 CREW 规矩不自己决定，见 §6。

## 3. 红 → 绿（原文）

先在**旧实现**上写验收（`SessionPathPlanTest` 当时走 `RelayPolicy.decide`），跑出红：

```
SessionPathPlanTest > 现场读数：同网段可直连且有授权时，首帧必须落在 3 秒预算内 FAILED
    java.lang.AssertionError: 首帧预算 4504ms 超出 3000ms 上限：选中的路径 RTT=869ms、
    关键帧 119689 B（同网段候选本来 2ms 就能到）
```

改完之后同一条用例（改走 `SessionPath.plan`）：839/0/2 全绿（见 §4），预算 178 ms。

**第二条红是我自己的第一个版本打出来的，它比修好更值钱**：第一版 `isConnectivityFailure` 只按**类型**判
身份类错误，结果错 pin 在 JSSE 里是 `SSLHandshakeException` 包着**裸 `CertificateException`**
（消息 `TLS_PIN_MISMATCH: …`，没有类型），于是被判成"这条路不通"→ 回落中继 → 把「身份变了」
洗成「直连偶发不通」（NYCD-34 的老病）。端到端用例先红：

```
SessionPathFallbackTest > 直连 pin 不符 → 不许换中继再试 FAILED
    javax.net.ssl.SSLHandshakeException: (certificate_unknown) TLS_PIN_MISMATCH: 期望 1111…1111，
    实际 83856cb4…4c6
```

改成"类型 + 消息标记（`TLS_PIN_MISMATCH` / `TLS_IDENTITY_CHANGED` / `TLS_CHAIN_INCOMPLETE` /
`TLS_CERT_EXPIRED` / `TLS_CERT_NOT_YET_VALID`）双重判据"后转绿。为证明这条规则是**载荷**的，
把标记判据临时改回 `else -> false` 重跑：

```
SessionPathFallbackTest > 直连 pin 不符 → 不许换中继再试 FAILED
    java.lang.AssertionError: 错 pin 绝不许被当成路径问题：javax.net.ssl.SSLHandshakeException:
    (certificate_unknown) TLS_PIN_MISMATCH: …
SessionPathPlanTest > 裸 CertificateException 带 TLS_PIN_MISMATCH 时也不许换路 FAILED
    java.lang.AssertionError: 错 pin 被当成路径问题 = 用中继把「身份变了」洗成「直连偶发不通」
```

恢复后 15/15 该两类的用例全绿。

## 4. 验证（数字都是本树实测）

| 项 | 命令 | 结果 |
|---|---|---|
| Android 单测基线 | `./gradlew :app:testDebugUnitTest --rerun-tasks`（基线先跑一次） | **820 / 0 / 2** |
| Android 单测（改后，两次） | 同上 | **839 / 0 / 2**（+19：`SessionPathPlanTest` 13、`SessionPathFallbackTest` 2、`LinkTuningTest` 1、`KeyframeResyncTest` +1、`SessionInfoTextTest` +2） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**；dup `ratio=0.014492 cap=17717 tokens=17117/1181120 headroom=600 blocks=10`，`ratchet[stale]`（input_digest `f5bdce8637cb → c6a81a9d06a2`，代码变了，不报警）；boundary 0 违规；authgate 40/40 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=23, messages=51, errors=31)` |
| 原生 | 未跑 | **未改动 native/**（`git diff --stat` 无 native 文件），MinGW ctest / MSVC 不适用 |

关于 `ratchet[stale]`：dup 的 ratchet 基线记的是 `5ae5227b` 的 digest，本分支改了代码，digest 必然不同，
门禁按要求"不报警、交 `--update-baseline`"。**我没有改基线文件**（那是 Captain 合并时的事），
dup 绝对值 1.45%、余量 600（> 200 黄色线）。

## 5. 没做到的 / DEFERRED

- **真机复验 DEFERRED**（本线程不碰手机）。三步验法：
  1. 用户在 `.217` 上装本分支 APK，同 WiFi 连 `.228`；
  2. 期望 logcat：`candidate plan=Direct …` 之后紧接 `path plan path=direct addr=192.168.110.228:7812 fallback=relay reason=candidate-reachable`，**没有** `relay grant received` 之后的 `path=relay`；面板「链路」那行写 `直连（不经服务器）`（若直连不通，则要出现 `path=direct→relay …` 与 `链路：… · 中继… · 直连 … 不通（…）`）；
  3. `first_frame=ok waited_ms=` 必须 < 3000。
- **"首帧 ≤ 3 s"是模型判断，不是真机测量**：公式写在 `SessionPathPlanTest.firstFrameBudgetMs` 的注释里
  （1 个请求 RTT + 慢启动 `W0=10×1460` 的 n 轮 + 串行化），输入全部取自 §现场读数。模型对中继是**低估**
  （现场 8.4 s 在途，模型 4.5 s），所以"模型也超 3 秒"是保守结论；局域网 2 ms 那一侧同理只可能更好。
- **收发缓冲的实际收益未验证**：`LinkTuningTest` 只证明"请求生效且不是空操作"（1 MiB vs 默认值），
  真机上首帧提前多少取决于路径 RTT 与内核 `rmem_max`。
- **票据被"白拿"**：直连成功时那张中继票不会被使用（一次性、自然过期）。被控端可能已经在等待配对，
  中继侧会在配对窗口后超时，无副作用；但中继侧日志会多一对 `relay_authed`。若要让宿主也"可直连就不上中继"，
  那是宿主侧改动，不在本线程。
- **未跑**：`go vet/test`（未改 Go）、Flutter（未改 Dart）、MSVC/MinGW（未改 native）。

## 6. 需要 Captain 拍板

1. 是否接受"直连成功时中继票闲置"（现状），还是后续让 `signaling.relay` 的申请也按可达性推迟
   —— 后者要动信令交互顺序，属扩协议量级。
2. "首帧请求更小的 IDR"：需要在 `protocol/schema/protocol.toml` 的 `session.keyframe_request` 加
   尺寸/质量提示并改宿主编码器。要做的话另开一条线程。

## 7. 清理

- 工作树 `C:\Users\DHL\.capy\work\nycd157\repo` 用完即 `git worktree remove`（分支保留）；
  `git status --porcelain` 只有本次改动的 9 个源文件 + 3 个报告/度量文件。
- 临时实验（把 `isConnectivityFailure` 退回类型判据）已还原，备份文件已删，无遗留脚本。

## 8. 与 main@6d61c3e6 的合并（本线程追加）

分支起点是 `5ae5227b`；本线程工作期间 main 前进到 **`6d61c3e6`**
（`merge(audio): NYCD-154 麦克风第三路媒体源（schema_rev 24）`、NYCD-156 工具条）。
为避免把 MainActivity 的冲突留给合并线程，我在干净 worktree 里 `git merge main` 后交付：
分支 head 变成合并提交（见文末「最终 head」）。

**冲突两处，按「两边语义都留」解**：
1. `MainActivity.startVideoDecoder`：NYCD-157 的「起步就要一颗 IDR」与 NYCD-154 的
   `sess.onAudioPacket = { … audioPlayer.push(…) }` 落在同一位置 —— 两段都保留
   （代码里是先 `sess.onDecoderWaitingForIdr()` 再 `onAudioPacket`；合并提交信息里
   「音频在前、IDR 在后」那句写反了，以代码为准）。
2. `reports/stage-b-metrics.md` 是生成物：取 main 版本后重跑门禁重新生成。

**合并树实测**：`gen.py --check` 12 文件一致（schema_rev=24, 55 消息）；
`:app:testDebugUnitTest --rerun-tasks` **880 / 0 / 2**（main 自身 861 + 我的 19）；
`runall.py` **10/10 PASS**，但 **dup 转黄：ratio 0.014897、cap 18242、tokens 18117/1216128、
headroom=125**（< 200 的黄色线）。

**归因（不是猜的，是同一台机器上量的）**：`main@6d61c3e6` 单跑 `--only dup` 是
`dup 17927 / cap 18177 / headroom 250`；本分支 3 个新测试文件与已有文件的 import 段形成 3 个匹配
（`SessionPathFallbackTest:1 ↔ SessionPathPlanTest:1` 53 tokens、`SessionFileQueueTest:5 ↔
SessionPathFallbackTest:5` 43、`RelayPreludeTest:3 ↔ SessionPathPlanTest:5` 41），把余量吃掉约 125。
**下一批怎么补**：`SessionChannelTest` / `SessionPinOptionalTest` / `PinByAddressTest` 各自还有一份
私有的 `selfSignedPin` getter，改成复用本批新增的 `TestSupport.SELF_SIGNED_PIN` 即可回收一部分；
再不够就按 CREW 的规矩抽公共段，**不抬 cap**。合并前建议 Captain 跑
`python tools/ci/dupcheck.py --update-baseline` 刷新棘轮（ratchet 目前 stale）。

**最终 head**：合并后再次重生成度量报告的那个提交（`git log -1 fix/NYCD-157-direct-path`）。

**更正**：上一条 `chore(ci)` 提交里误带进了我用来数重复块的临时分析脚本 `dupmine.py`（19 行，仓库根）。
本提交把它删掉；工作树最终 `git status` 为空。文件仍在历史里（无凭据、无逻辑），不为它改写已提交的历史。
