# NYCD-167 蜂窝网 + 信令模式：选路竞速、判定不再 fail-open、状态文字不再撒谎

## Outcome

分支 `feat/NYCD-167-candidate-race`，从 main `9fce66df` 起，**本地提交、未 push、未开 PR**。
代码提交 `71f19d1a`（其后只有本报告这一条提交，head 见 `git log`）。
只动 `apps/android`（+ 门禁重生成的 `reports/stage-b-metrics.md` 与本报告）。

**结论：现场那句「（直连）」不是一个原因，是三层叠在一起。**

1. **判定层 fail-open（根因）**：`CandidateRouting.route()` 是 `parseIpv4(addr) ?: return Route.Direct`
   —— 任何 IPv6 候选（ULA / 链路本地）都被当成"可直连"；同一函数里 `inSameSubnet` 在
   `prefixLength = 0` 时算出 `mask = 0`，于是**任何**私有地址都"同一网段"。两处都是
   "判不出来就当能通"，而判错一侧的代价正好是用户多等一个超时。现场面板写着
   `正在建立会话通道：192.168.110.228:7812（直连）…` 就是这条判定的产物。
2. **顺序（根因）**：`SessionClient.connect()` = `udpTransport() ?: openTcpTransport()`，
   打洞（STUN 链 0.5–1.5 s + 打洞预算 3 s）永远排在直连/中继前面；`openPlanned` 的
   DirectFirst 又只在直连**失败之后**才拨中继。而 native 宿主的 accept 循环里
   `udp_punch` 是**阻塞**的（`native/common/src/session/host_runner.cpp:236-267`：
   `Accept` → `udp_punch`（最多 3 s）→ `relay_grant`），所以只要客户端提交过
   `punch_offer`，被控端在打洞预算跑完之前连中继的配对都不接。跨网络时
   "先打洞、再直连、最后中继"必然 > 3 s —— 这不是"感觉慢"，是顺序决定的。
3. **文案（根因）**：`plannedChannelTarget` 对 DirectFirst 一律写「（直连）」，回落文案
   只在会话**已经建成之后**才改写 `sessionChannelTarget`。整个等待期界面都在说"直连"，
   而事实上另一条腿（中继）根本还没开始拨。

**没有加开关、没有抬阈值、没有删断言。** 三层的修法分别是：判定改成三态且判不出来
不冒充可直连；拨号改成并发竞速（中继让位 300 ms）；文案改成每个后缀都对应一个事实。

## 改了什么（file:line）

### 判定：三态 + IPv4/IPv6 同一套判据

- 新增 `apps/android/app/src/main/java/com/nycdesk/app/net/LinkReachability.kt`
  - `classify()`:55 —— `SameLink / CrossLinkPrivate / Public / Unknown`。
    IPv4 私有段（10/8、172.16/12、192.168/16、169.254/16、100.64/10）只在**本机有一块网卡
    与它同网段**时才 `SameLink`；IPv6 ULA（fc00::/7）按 **/64** 比；
    **链路本地（fe80::/10）一律 `CrossLinkPrivate`**：`fe80::/64` 对每台机器都是同一个前缀，
    没有 zone 时拿它比 /64 会把任何一台机器的链路本地地址都判成同链路（又是 fail-open）。
  - `usablePrefix()`:99 —— 前缀 0 不是"信息"而是"没有信息"，不参与同网段判定；
    `inSameSubnet()`:150 对 `bits == 0` 直接返回 false（旧式 `mask = 0` 会让一切地址匹配）。
- `net/CandidateRouting.kt`
  - `plan()`:85 用 `LinkReachability.classify` 给每条候选打标，优先"已证实同链路"，其次才是
    "判得出来但没证实"（公网/主机名）；`Plan.directConfirmed`(:46) 把"这是事实还是猜的"带给界面。
  - `localLinks()`:143 返回 IPv4 + IPv6（ULA 的 /64 比较要有本机 v6）。
  - `isWildcard` 现在也认 IPv6 的 `::`（以前只滤 `0.0.0.0`）。

### 拨号：并发竞速（新增 `net/PathRace.kt`）

- `PathRace.run()`：几条互斥的传输腿同时开拨，先可用先赢；`Attempt.headStartMs` 是让位窗口
  （中继 `RELAY_HEAD_START_MS = 300L`，`net/SessionChannel.kt:67`）。
  - 让位窗口内已经有人赢了 → 睡着的腿醒来**一个包都不发**（`skipped`）。少了这一条，
    每次局域网连接都会在服务器上多挂一条半开的中继会话（被控端一次只服务一条会话）。
  - `isFatal` = 身份/策略类失败立刻中止整局（NYCD-34 的老病：不许把「身份变了」洗成
    「直连偶发不通」）。
  - 晚到的赢家由它自己的线程 `close`，不留半开 socket 给对端 accept 循环白等握手超时。
  - 一行可 grep 的事实：`path=raced winner=relay elapsed_ms=418 leg=direct at=1ms event=started
    leg=direct at=203ms event=failed detail=java.net.SocketTimeoutException… leg=relay at=301ms
    event=started leg=relay at=418ms event=ready`。
- `net/SessionChannel.kt`
  - `openPlanned()`:135 分两条策略：
    - `RelayFirst`（候选已判定跨链路）→ **中继立刻开拨**，`punch=skipped reason=relay-first`(:186)；
      中继不通才回头试打洞。
    - `DirectFirst` → 先打洞（同链路最好的那条路，NYCD-166）；打洞没成再让
      `direct` 与 `relay`（让位 300 ms）并拨。
  - `RELAY_HEAD_START_MS = 300L`(:67) 的理由写在常量注释里：局域网直连一个 RTT 就通，
    300 ms 之后中继才动 → 局域网**一个中继包都不多发**；注定不通的直连在 300 ms 内赢不了，
    中继这时已经在接。
  - `Opened.raced` 带竞速那一行（日志/面板可读），`Opened.fallback` 在"中继赢了、直连失败"时
    也填（以前只在 TLS 阶段回落时填）。
- `net/SessionClient.kt`
  - `openLeg(leg)`:646 —— 只建**传输**（Punch / Direct / Relay），不跑会话 TLS；
    `establishOn(raw)`:655 —— 赢家那条流上跑会话 TLS / pin / SRP（与原来逐字节相同）；
    `noteUdpFallback()`:664 —— 打洞跑在直连那个实例上，赢的是中继时把那行失败搬过来
    （否则 `path=udp_fallback stage=…` 随输家一起丢掉）。

### 文案：每个字都对应一个事实

- `net/ConnectProgress.kt`
  - `plannedTarget()`:43 —— DirectFirst 已证实 → `X:port（直连）`；未证实 →
    `X:port（直连未确认，同时准备中继 Y）`；RelayFirst →
    `Y:port（中继；直连不可能：候选 X:port 不在本机网段）`。
  - `racing()`:61 `正在尝试直连 X、同时准备中继 Y…`；`directFailed()`:69
    `直连 X 不通（原因）→ 已切中继 Y…`；`connectedLine()`:90
    `已连上：中继/打洞/直连 <实际地址>（rtt …）`，没量到就明写"rtt 未测量"。
- `MainActivity.kt`
  - `setConnectNote()`:4863 —— 竞速每一步写连接页那一行（同一个 `busy` 守卫）；
    `plannedTarget` 替换了原来的私有 `plannedChannelTarget`(:4990/:4992)；
    `onProgress` 接进 `connectSessionChannel`(:5008)；
    成功后 `sessionPathNote` 写实际路径 + 真量到的 RTT(:5321-5328)。

## 红 → 绿（原文）

### A. 判定 fail-open（把 `LinkReachability` 改回旧判据：非 IPv4 一律 Public；旧式 `mask = 0`）

```
CandidateRoutingTest > 同一个 64 的 IPv6 ULA 候选可直连 FAILED
CandidateRoutingTest > IPv6 ULA 候选在蜂窝网下不许直拨 FAILED
CandidateRoutingTest > IPv6 链路本地候选在蜂窝网下不许直拨 FAILED
15 tests completed, 3 failed
```

```
CandidateRoutingTest > 本机前缀不可用（0）时不许判成同网段 FAILED
15 tests completed, 1 failed
```

（第二次是单独把 `inSameSubnet` 恢复成旧式 `if (bits == 0) 0 else …`；
第一次的变异只改 IPv6 分支，所以前缀那条当时还是绿的 —— 两条守卫各管一半，如实记在这里。）

### B. 串行 → 竞速（`PathRace.run` 改成按顺序一条一条跑 + `relayFirst` 改回旧 `open(relay=…)`）

```
PathRaceTest > 直连挂住时中继在 3 秒内接上 FAILED
PathRaceTest > 中继路径从按下连接到首帧不超过 3 秒 FAILED
PathRaceTest > 输的那条腿的失败原因进事实列表 FAILED
PathRaceTest > 身份类失败立刻中止，不许用中继接着试 FAILED
PathRaceTest > 两条腿都不通时每条原因都在 FAILED
SessionPathFallbackTest > 跨链路候选 → 中继立刻开拨，不为打洞白等 FAILED
27 tests completed, 7 failed
```

修后同一批全绿；另两条既有边界用例照旧绿：
`打洞失败 → 必须回落到中继`、`直连 pin 不符 → 不许换中继再试`（后者现在还额外证明了
让位窗口的价值：错 pin 在 300 ms 内失败，中继**一次都没被拨**，`relay.accepted == 0`）。

### C. 文案（把 `plannedTarget` 改回旧的 `plannedChannelTarget` 字面量）

```
ConnectProgressTest > 同链路候选照旧写直连 FAILED
ConnectProgressTest > 判不出来的候选要写未确认 FAILED
ConnectProgressTest > 跨链路候选的计划文案不许写「（直连）」 FAILED
16 tests completed, 3 failed
```

### D. 首帧时间（≤3 s）怎么量的

- 断言在 `PathRaceTest > 中继路径从按下连接到首帧不超过 3 秒`：假连接工厂（每条腿是一个注入的
  `open`）—— 直连腿挂满 6 s（蜂窝网拨私网地址的形态）、中继腿 200 ms 就绪、让位 300 ms；
  然后串上 300 ms 的"建链"假动作与 100 ms 的"首帧"假动作，**墙钟**累加断言 ≤ 3000 ms。
- 反面控制在同一个文件里：把现场旧顺序的读数（STUN 500 + 打洞预算 3000 + 中继 200）
  相加必须 > 3000 ms —— 否则"≤3 s"这条检查没在检查东西。
- 本机集成（真 socket）：`SessionPathFallbackTest > 跨链路候选 → 中继立刻开拨，不为打洞白等`
  用真 TLS 服务端 + 假中继，断言 `punch_offer` **一次都没提交**（`onLocalReady` 计数为 0）
  且整次建链 < 1500 ms。真机首帧没有测，见下面的 DEFERRED。

## 验证数字（本树实测，2026-12-07）

| 项 | 结果 |
| --- | --- |
| Android `:app:testDebugUnitTest --rerun-tasks` | **1037 / 0 失败 / 3 跳过**（基线 1016/0/3，+21 条） |
| 新增用例 | CandidateRouting +6、ConnectProgress +7、PathRace +7（新文件）、SessionPathFallback +1 |
| 门禁 `python tools/ci/runall.py` | **10/10 PASS** |
| dup | 19688 / cap 20261 / **headroom +573**，`input_digest=71ae8a249c26`，ratchet `stale`（基线 digest `5aec4ea84c6e`，代码变了；按纪律不 `--update-baseline`，留给合并） |
| `runall.py --selftest` | **44/44 DETECTED -> OK** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=25） |
| native | 未改动（MinGW/MSVC 不适用本分支） |

## 真机 5G 验收（DEFERRED，三步，交给用户）

本线程**未碰任何手机**、未出包。

1. 用本分支构建宿主 + APK（手机 5G、被控端在家里局域网），点一次连接，等首帧。
2. 手机 logcat（`adb logcat -s nycdesk`）：
   - 期望先看到 `punch=skipped reason=relay-first candidate=192.168.110.228:7812 relay=…`，
     然后是 `path=raced winner=relay elapsed_ms=…`（< 3000），最后 `path connected 已连上：中继 …（rtt …）`；
   - 若走的是直连（同 WiFi）：`path=raced winner=direct` 且**没有** `leg=relay … event=started`
     （中继一个包都没发）。
3. 宿主日志：`grep -E "p2p_path=|session_link=|relay_grant" host.log` —— 这次应当没有
   `p2p_path=udp_failed`（跨链路不再提交 punch_offer）；`session_link=relay` 或 `session_link=udp`。

## Needs

- **跨网打洞要不要保留**：这一批为了"蜂窝网 ≤3 s 出首帧"，在候选已判定跨链路时**不再提交
  `punch_offer`**（打洞只在直连可能成立时先试、以及中继失败后回退时试）。原因是 native 宿主的
  accept 循环把打洞放在中继之前且阻塞（`host_runner.cpp:236-267`）—— 只要客户端提交了 offer，
  被控端就会先跑满 3 s 打洞预算，中继必然被推迟。**根治在 native 侧**：打洞期间也要轮询中继票
  （或把打洞放进独立线程），那一批做完之后"跨网打洞 + 中继并发"可以同时成立。需要 Captain 决定
  是否另开一条 native 线程。
- dup 基线刷新与 `rules.lock.json` 重签留给合并者（本分支 digest 已变，ratchet 显示 stale）。
- 真机三步由用户执行（见上）。

## Cost

本线程墙钟约 50 分钟（06:58–07:48 Asia/Shanghai）；Android 单测跑了 9 轮（全量 2 轮 + 定向 5 轮 +
红证据 4 轮）、门禁 3 轮、selftest 2 轮。无付费 API。

## Lesson

- **"判不出来"必须与"能通"分开**：`?: return Route.Direct` 这种写法在可达性判定里等于
  "我不知道，那就当能通"，而它的代价是用户多等一个超时。三态（同链路/跨链路/不知道）
  比布尔多写十行，但把"界面写的字"与"事实"绑在了一起。
- **并发不是把两件事同时启动就行**：被控端是单线程 accept 循环，两条腿同时"建会话"会互相挡路
  （一条半开的 TCP 会让它卡在 TLS accept 上等满握手超时）。所以竞速放在**传输层**、输家立刻关闭，
  而且慢腿要有让位窗口 —— 否则局域网每次连接都在服务器上多挂一条半开会话。
- **一个字的谎话要三层才能补上**：面板写「（直连）」时，判定、拨号顺序、文案三处各自都"没错"，
  错的是它们之间的接缝。修的时候必须三层一起动，只改文案就是给谎话换一种说法。
