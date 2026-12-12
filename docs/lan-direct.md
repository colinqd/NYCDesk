---
status: current
as_of: 2026-12-10
owner: project-maintainer
scope: 主控端「直连」与「信令服务器」两条建链路径；区分点是不经/经信令服务器
---

# 直连与信令：从输入地址到看见画面

本文按 **2026-12-10 的代码**重写。两条路必须分开读：

| 入口 | 是否经过信令服务器 | 代码入口 |
|---|---|---|
| **直连** | **不经过**。主控端直接拨被控端 `host:port` | Android `apps/android/app/src/main/java/com/nycdesk/app/net/DirectLink.kt` |
| **信令服务器** | 经过。先 `lookup` 找到被控端，再拨候选/中继 | Android `apps/android/app/src/main/java/com/nycdesk/app/net/SessionPath.kt`、`MainActivity.kt` |

界面上的字段按 `docs/ui-ia.md` §3.2 分开：直连只出现被控端地址/端口 + 配对码；信令只出现
服务器 + 配对码。**不要把被控端 IP 填进信令服务器输入框** —— 它的失败提示会明确说这里要填服务器。

## 1. 直连（不经信令服务器）

Android 的直连入口是 `MainActivity.connectDirect()`，它只调用 `DirectLink.open()`；后者的
`ConnectionFactory` 里虽然有一个 `signaling()` 方法，但直连路径从头到尾不调用它 ——
`DirectLinkTest` 用「一被调用就 fail 的桩」把这条结构事实钉住，而不是靠在日志里找不到地址来反推。

建链顺序是安全语义：

1. **探测身份**（`DirectProbe`）：只做一次 TLS 握手，取对端**叶子证书的 SPKI**（64 位 hex），
   校验有效期；这一跳不发送配对码、不发送任何会话帧、不做 SRP。
   **两个预算是分开的**：拨号（TCP connect）2 秒（`DirectProbe.DIAL_TIMEOUT_MS`，局域网一个 RTT），
   连上之后等 TLS 6 秒（`DirectProbe.HANDSHAKE_TIMEOUT_MS`，与 `SessionClient` 的握手读同一个量级）。
   合成一个数就会在「宿主刚重启、7812 已在 listen 但 accept 循环还没回来」时必然误判成没回应 ——
   宿主启动空白实测 6.05 秒（COL-264 追查）。
2. **确认身份**（`DirectPin`）：
   - 记录一致 → 直接建会话；
   - 第一次见 → 必须用户确认（TOFU）；
   - 记录变了 → **拒绝**，没有「继续」按钮。身份变了还继续，等于把中间人当成新设备。
3. **建会话**（`SessionChannel.open`）：仍用第 1 步的 pin 钉住这次 TLS 会话，再走 SRP/配对码。
   探测与会话是两条 TCP；中间被换证书时第二段以 `TLS_PIN_MISMATCH` 失败，不会换一张证书继续聊。

每一步失败后**最多再试一次**，且只对**超时与不可达**（`SocketTimeoutException` /
`ConnectException` / `NoRouteToHostException`）重试。身份类失败一次都不重试 ——
证书变了、pin 不匹配、配对码错都是确定的事实，重试只会把它们洗成「连接超时」
（NYCD-34 的老病）。白名单在 `DirectLink.retriable()`，重试会打一行 `direct_retry …`。

直连地址的格式由 `DirectAddress.parse` 校验：`主机:端口`，IPv6 必须写 `[fe80::1]:7812`；
空串、缺端口、端口越界、多个冒号都在连接之前报错，不把底层 `UnknownHostException` 直接丢给用户。

## 2. 信令服务器

### 2.1 先连服务器

`SignalingClient` 用 TLS 连服务器，身份来自：签名 manifest / 端点配置 / 用户手填 pin / TOFU
（`ServerPinPolicy`、`SignalingTrust`）。然后 `ping` 确认协议口径，再用配对码 `lookup`：

- 配对码经 `ConnectCode` 规范化：只删空格与 `-`、只把 ASCII a-z 转大写；长度 6–64 码点。
- `lookup_reply` 给出被控端候选（`Candidate`）、会话 pin（`session_pin`）与屏表。
- 随机码用后失效；自设码（`--pair-code` / 设置里的长期码）可以重复 `lookup`，所以重连不必换码。

### 2.2 选第一条候选（`CandidateRouting`）

`CandidateRouting.plan()` 只依据本端能观测到的事实：

1. 丢掉空地址、端口不在 1..65535、通配地址、以及「本机不在回环上却指向回环」的候选。
2. 用 `LinkReachability.classify()` 判三段：
   - **同链路**（本机某块网卡与候选同网段）→ 拨，TCP 预算 **2 秒**（`LAN_DIAL_TIMEOUT_MS`）；
   - **公网** → 拨，预算 **6 秒**（`WAN_DIAL_TIMEOUT_MS`）；
   - **私有地址但跨链路** → 不拨，直接 `Route.Relay`；拨出去只换来一次超时。
3. 判不出来的（主机名）保持既有行为去拨，但 `directConfirmed=false`：调用方必须同时准备中继，
   界面也不许写「（直连）」。

### 2.3 再排路径（`SessionPath`）

- 可直连：`DirectFirst`，中继票据只作后备；直连失败按**白名单**回落中继
  （超时/拒绝/路由不可达/socket 异常/握手失败）。
- 只能中继：`RelayFirst`；票据过期/缺字段就是明确失败，不换成一条一定不可达的直连。
- 两条都不通：`Unreachable`，把每条腿的原因都写出来（`ConnectProgress.allLegsFailed`）。

UDP 打洞（`PunchExchange` / `StunProbe` / `PathRace`）是有候选时才尝试的一条腿；打洞失败
回到 TCP 直连或中继。

打洞这条腿有两道**硬预算**（COL-243，2026-12-10 真机）：

- **整段 8 秒**（`SessionChannel.PUNCH_BUDGET_MS`）：STUN 候选链 + 端点交换 + 探测 + 首片串起来
  没有上限，任何一段卡住都让界面永远停在「正在尝试打洞」。到点判这条腿没成，改拨中继，界面换成
  「打洞没成 → 正在通过中继连接 …」（`ConnectProgress.relayAfterPunch`）。
- **洞通了之后 5 秒**（`PUNCH_HANDOFF_MS`）：探测一来一往不等于这条流能用。现场打洞宣布成功后，
  同一条通道上的会话 TLS 整整 10 秒一条记录都收不到。收不到对端的首片就改拨中继。

两道预算到点都是**这条路没成**，不是整次连接的结论：`LegDeadline.Expired` 在
`SessionPath.isTransportFailure` 的白名单里，于是 `directFirst` 会继续拨下一条腿（有后备票据
就中继，没有就普通 TCP 直连）。这一条是 COL-259 的根因修复 —— 以前它不在白名单，5 秒一到整次
连接被抛掉，而旁边那条好好的 TCP 直连一次都没拨过。

预算是**活性预算**（COL-259 第二轮）：5000ms 仍然是 5000ms，但按 `ActiveBudget` 的「前台毫秒」
记账 —— `MainActivity` 在 `onStop` 里 `pause()`、`onStart` 里 `resume()`，App 在后台时时钟**冻结**。
用户切到别的 App 那几秒不是「对端没回应」，不该把一次能成的握手判死；而真正的死连接仍然在 5 秒
前台时间内到点。判据有两半（`LegDeadlineTest`）：前台 50ms + 后台 250ms 墙钟 + 前台 40ms、预算 100ms
必须**成功**；前台 300ms 无进展、预算 100ms 必须**超时**。

「超时」这条事实必须活过改拨：交接的 `Expired` 本来会被转成一句字符串，改拨的腿再失败时界面就只
剩一个普通 socket 异常。现在最终失败由 `ChannelDeadlineFailure` 包一层（`Expired` 进 cause 链保留
stage 与实际预算，原失败进 suppressed），身份类失败**不包**（换条路它一样失败，NYCD-34 的老病）。

界面文案按**同一个事实**给：`ConnectProgress.channelDeadlineHint` 写「建立会话通道超时
（打洞交接）：5000ms 内 192.168.x.x:7812 没有回应」，并在这次连接期间 App 退到过后台时点名
「进程可能被系统挂起、握手停在原地」。**它不提 pin**：预算到点与本端有没有 pin 无关，把原因写成
pin 会让人去改那个 64 位 hex。选哪一句由 `ConnectProgress.channelDeadlineText`（纯函数）决定，
不写在 Activity 里。CLI 侧同一时刻的证据是 logcat 的
`channel_deadline budget_ms=5000 stage=punch_handoff backgrounded=true direct=true`。

握手全程在保活前台服务（`SessionForegroundService`，类型 `connectedDevice`）下进行：
`SessionLifecycle.beginConnect()` 在用户点连接、界面仍可见的那一刻就返回 `StartKeepAlive`，
失败/取消（`connectFailed` / `userDisconnect`）返回 `StopKeepAlive`。服务把「起没起来」写进
logcat（`fgs.foreground type=connected_device ok=…`、`fgs.start_refused`、`fgs.foreground_refused`），
被 ROM 拒绝时降级成没有保活的会话而不是崩掉 —— 这一行日志是「握手为什么停住」的唯一现场证据。

判定「打通」的口径是**同一个地址**上的两向证据（该地址发过探测给我们、我们打给它的探测被它 ack
过至少 2 条，`kAcksForPunched`）—— 两个全局布尔会把「探测来自 A、ack 来自 B」拼成一次成功，
而交给可靠流的地址是 A，那段字节从此全发进一个从没回过我们的地址。实际走哪条路只在 `ConnectProgress.connectedLine` 里写**真的量到的**
那一条（打洞 / 中继 / 直连），直连没有会话层 RTT 时就写「rtt 未测量」。

## 3. 连接过程的每一级

`ConnectStage`（`apps/android/app/src/main/java/com/nycdesk/app/net/ConnectProgress.kt`）：

| 级别 | 显示 | 事实来源 |
|---|---|---|
| `PREPARE` | 检查地址与配对码 | `DirectAddress` / `ConnectCode` |
| `IDENTITY` | 核实被控端身份 | `DirectProbe`（仅直连） |
| `SIGNALING` | 连接信令服务器 | `SignalingClient.connect/ping` |
| `LOOKUP` | 核实配对码 | `signaling.lookup` |
| `ROUTE` | 判定直连是否可达 | `CandidateRouting.plan` |
| `CHANNEL` | 建立会话通道 | `SessionChannel.open` / `SessionPath` |
| `FIRST_FRAME` | 等待首帧 | 会话帧回调 |

失败时那一行必须带路径：`failureStatus(stage, direct)` 会写「失败于：…（直连）」或
「失败于：…（中继）」。路径不能省：`connectStage` 是整页共用的字段，直连失败时若沿用上一次
服务器模式的阶段，用户会跑去查一台根本没参与的服务器。

身份/策略类错误（`TLS_PIN_MISMATCH`、`TLS_IDENTITY_CHANGED`、`SRP`、`AUTH_FAILED`、
`PAIR_CODE`）**不翻译**成「网络不通」，也不进入中继回落 —— 换条路它们还会以同样方式失败。

## 4. 被控端：监听与单会话

宿主 `--serve` 的启动横幅（`native/common/src/session/host_runner.cpp`）：

```
port=<真实端口>
lan_addr=<本机局域网 IP>:<端口>
session_tls=on spki_pin=<64 hex>
auth mode=srp
```

- 监听**只开一次**；会话结束后回到同一个 accept 循环，不关监听、不退避（NYCD-202）。
- 同一时刻仍只服务**一条**会话；第二台主控端在第一条结束前连不进来，界面提示「被控端一次只服务一条会话」。
- 每条会话结束打 `serve_session_end index=… status=…`；日志里 `port=` 只应在启动时出现一次，
  会话之间再出现 `port=` 说明跑的是旧宿主。
- 被控端没有配对码时，只有显式声明「本会话不认证」才允许启动；不允许静默明文。
- **判活不在会话循环里**（COL-242）：`--peer-silent-ms`（默认由心跳窗口推出：
  `heartbeat_ms × heartbeat_miss + heartbeat_ms` = 12000ms，改心跳常量时跟着变）内一个字节都没收到 →
  宿主自己收工，日志 `session.end reason=peer_silent`，随后照常 `session.done`（界面回「在线」）。
  `--host-stall-ms`（默认 45000）内循环一拍都没推进 → 判本进程卡死，打 `session.end reason=host_stalled`
  后以退出码 **70** 退出，由壳按「配对码不变」重启。为什么要有第二条：唯一的传输层判死
  （9 秒静默）与采集/编码在**同一条线程**上，循环卡住时它也不会发生——现场（pid=14956）
  就是这样卡了 16 分钟，对端的 FIN 一直挂在 CLOSE_WAIT 里。

## 5. 首帧、断开与重连

- 首帧：解码器起来后 1 秒没有输出帧，客户端要一颗 IDR；首帧上屏记 `first_frame=ok waited_ms=…`，
  没有则记 `first_frame=none reason=…`。这段属于会话层，不属于选路。
- 主动断开：先置 `connected=false` 再关 socket；宿主必然走到 `session.done`。
- 重连：重新 `lookup` 并重新选路；同网段仍直连，换到蜂窝按可达性走中继或明确失败。
  重连那行由 `ReconnectPath.line()` 固定为 `重连：打洞|中继|直连 reason=…`，不写「已重连」了事。

## 6. 安全边界

- **信令**：TLS 1.3 + 服务端身份（签名 manifest / 端点配置 / 手填 pin / TOFU）。
- **会话**：TLS 1.3。身份优先级：手填 pin > 签名 manifest / 端点配置 > `lookup` 下发的会话 pin >
  配对码认证。空 pin + 配对码也仍然加密，由 SRP-6a 认两端；两者都没有时拒绝，不会静默明文。
- **直连**：TOFU 钉的是被控端**叶子证书**的 SPKI；变了就拒绝，不提供「继续」。
- **残余风险（如实写）**：只靠配对码认证时，TLS 不钉 pin，同一局域网的主动中间人理论上可以
  转发两条 TLS 连接。需要更强保证时，在被控端启动横幅抄 `spki_pin` 填进主控端的会话 pin；
  填了就会严格校验。

## 7. 当前验证状态

| 路径 | 验证到哪一跳 | 证据 |
|---|---|---|
| 直连：探测 → TOFU → 建会话 | JVM 单测（含真 TLS 桩） | `apps/android/app/src/test/java/com/nycdesk/app/net/DirectLinkTest.kt`、`DirectLinkRealTlsTest.kt`、`DirectPinTest.kt` |
| 候选可达性判定 | JVM 单测（经 `CandidateRouting.plan`） | `CandidateRoutingTest.kt` |
| 选路/回落/不可达 | JVM 单测 | `SessionPathPlanTest.kt`、`SessionPathFallbackTest.kt` |
| 监听只开一次、会话之间可再连 | 宿主 CLI 三连 | `reports/NYCD-202.md` |
| 真机同 WiFi / 换蜂窝 | **DEFERRED**（本机不碰真机） | 按 `reports/NYCD-160.md` 三步由用户点 |

## 8. 排障对照

| 现象 | 先看哪里 | 通常是什么 |
|---|---|---|
| 「连不上信令服务器…」 | 地址/端口、服务器进程 | 填的是被控端 IP；或手机与服务器不在同一网络 |
| 「被控端 2 秒内没有应答」 | 被控端是否还在等待连接；是否已有另一台连着 | 单会话被占用 / 被控端已退出 / 不在同一 WiFi |
| 面板写「中继」 | `path plan` 行与 `SessionPath.describe()` | 同网段判定失败（网卡/前缀不对），或直连真的不通 |
| 直连时「身份变了」 | `DirectPin` 记录与启动横幅 `spki_pin` | 被控端换了证书；没有「继续」，需要用户确认或清记录 |
| 断开后立刻重连失败 | `session.done` / `serve_session_end` 后是否又出现 `port=` | 有第二次 `port=` 说明跑的是旧宿主（NYCD-202 之前会关监听） |
| 界面一直写「被控制中」、重连进不来 | `session.end reason=…`、`host_stall`、进程退出码 | `peer_silent` = 对端确实没了（宿主已收工）；`host_stalled`/退出码 70 = 会话循环卡死（采集/编码），壳会重启宿主 |
| 重连被说成「配对码无效」 | 信令服务器的 `lookup_failed code=…` 行（`PAIR_CODE_INVALID` / `RATE_LIMITED`，带 `code_sha8` 与 `retry_after_ms`） | 码没改过却报无效：多半是被控端在服务器上短暂缺失（掉线/重启）后主控端连续重试撞上限流；等十几秒再试，不用改码。服务端此前只打成功的 `lookup`，失败一行都没有（COL-242 第三轮补上） |
