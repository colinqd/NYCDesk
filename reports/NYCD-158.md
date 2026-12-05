# NYCD-158 远程低延迟：UDP 打洞接线成 P2P 通道（第一段：宿主侧接线 + 延迟判据）

- 分支：`feat/NYCD-158-p2p-transport`，起点 main `ea882637`
- 真机：**没碰任何手机**（按 CREW 2026-12-04 口径，真机一律 `DEFERRED`）
- 范围：本段只做任务书的**第 1 步（宿主侧接线）与第 4 步（可量化判据）**，外加主控端侧的产品接线。
  **第 2 步（Android/Kotlin）没做**，见 §7。

---

## 1. 根因：为什么"延迟太高"不是这一层能修的，但这一层必须接上

用户现场：手机 5G → 中继 `100.27.204.28:8443`（美东 AWS）→ 家用宽带，面板 `RTT 894 ms`，
鼠标每一个动作都是一个来回。我们从家里到中继的 TCP 握手实测 240 ms，所以 894 ≈ 2×(手机→中继 + 中继→家)。
**这 894 里没有一行是本仓库的代码延迟，它是"数据要多走一台美东服务器"的物理成本。**

那么本线程的价值在哪：仓库里**已经有一整套 UDP 打洞实现**（NYCD-147：`udp_punch.cpp` 状态机、
`udp_stream.cpp` 可靠有序流、`stun.cpp`、`session/p2p_path.cpp` 的 `OpenUdpPath`），而
`OpenUdpPath` **一个调用方都没有** —— 打洞成功了也没有人用。于是用户只能走中继。

所以第一段的全部工作是：**把已有组件接进会话，并且把"接上了没有、省了多少"变成可以断言的数字。**

## 2. 改了什么（file:line）

| 文件 | 内容 |
| --- | --- |
| `native/common/include/nycdesk/session/p2p_wiring.hpp`（新） | 接线层契约：端点↔`PunchEndpoint` 唯一转换点、`PunchExchange`、`PunchRole{kHost,kClient}`、`PunchAttempt` |
| `native/common/src/session/p2p_wiring.cpp`（新） | `RunPunchExchange()`：等/提交 offer → STUN → 打洞 → 交出通道；每个失败都带 `stage=` 与人读原因 |
| `native/common/include/nycdesk/session/p2p_path.hpp:78` | 新增 `kNextLevelSuffix` / `EmitPathLog()`（两条路径共用一份文案与日志口） |
| `native/common/include/nycdesk/session/p2p_path.hpp:96` | 新增 `AcceptSessionOverPunchedUdp()`（被控端侧），与 `DialSessionOverPunchedUdp()` 对称 |
| `native/common/src/session/p2p_path.cpp:69` | 实现：只是把入参类型固定成"打洞出来的通道"，**pin/版本/防重放仍只有 session_tls 一份** |
| `native/common/include/nycdesk/signaling/signaling_client.hpp:75` | `SubmitPunch()`（113→114）/ `WaitPunchOffer()`（113 转推队列） |
| `native/common/src/signaling/signaling_client.cpp:176` | 泵分发 113 入队；`RoundTrip` 增加可传 timeout |
| `native/common/include/nycdesk/signaling/punch_exchange.hpp`（新） | `signaling::Client` → `session::PunchExchange` 的适配器（两端共用，含 `SeedOffer`） |
| `native/common/include/nycdesk/session/host_runner.hpp:77` | `HostConfig::udp_punch`（第三条路，与直连/中继同时武装） |
| `native/common/src/session/host_runner.cpp:183,230-268` | `LinkKind::kUdp`；`AcquireSessionSocket` 每拍先问打洞，成功走 `AcceptSessionOverPunchedUdp` |
| `native/host/main.cpp:1789-1835` | 打洞回调（真 `SteadyClock`、`OpenUdpSocket`）、`--stun <addr:port>`（缺省 = 信令主机:3478） |
| `native/common/include/nycdesk/session/client_runner.hpp:422` | `ClientConfig::udp_punch` |
| `native/common/src/session/client_runner.cpp:1454-1486` | 拨号前先试打洞；成功 `path=udp_punched`，失败 `path=udp_fallback reason=…` 后照常拨中继/直连 |
| `tests/native/p2p_wiring_test.cpp`（新，6 条） | 判据（见 §3） |
| `tests/native/udp_nat_sim.hpp` | 夹具三处：`SetBaseDelayMs`（固定单向延迟）、STUN 应答替身（含 RFC 5389 响应拼装）、公网目的地可达性修正 |

## 3. 可量化的判据（先红后绿）

夹具：用户态 NAT 替身 + 假时钟，注入 **300 ms 单向 + 1% 丢包**（`SetBaseDelayMs(300)` / `SetLoss(0.01, seed)`）。

| 用例 | 实测 | 断言 |
| --- | --- | --- |
| `p2p_wiring_punched_input_rtt_under_injected_delay` | 输入往返 **600 / 600 / 600 ms**（预算 650 = 注入 RTT+50） | ≤ 650 且 ≥ 600（下界保证量的是链路，不是函数被调用了） |
| `p2p_wiring_relay_path_rtt_is_sum_of_hops` | 中继两跳模型 **1200 / 1200 ms** | ≈ 4×300（"端到端 RTT 之和"） |
| `p2p_wiring_blocked_nat_reports_fallback_reason` | `打洞超时 3000ms：19 轮探测、目标 1 个、收到 0 个探测 / 0 个 ack … → 走下一级（中继/直连）`，`elapsed=3000ms` | 原因必须是打洞那一级的，**不许出现"连接超时"**，且预算真的用满 3 秒 |
| `p2p_wiring_host_without_offer_opens_nothing` | `p2p_path=udp_failed stage=peer …`，`socket_opens=0`，`elapsed=0` | 没人打洞时**一个 socket 都不开**，不用"等 3 秒"冒充结论 |
| `p2p_wiring_peer_unsupported_falls_back_without_probing` | 同上，`socket_opens=0` | 对端 `supports=false` 立刻回退 |
| `p2p_wiring_endpoint_maps_both_directions` | — | `PunchEndpoint`↔`PunchPeer` 双向无损（observed/local_port/supports/mapping） |

**判据口径与任务书的差别**：任务书写「≤ 注入 RTT×1.2 + 50」，即 770 ms；本段取 **650 ms（= RTT+50）**，
比任务书更严。修改 `kPunchedBudgetMs` 即切换口径。

### 红过的方式（每条都真跑过，输出原文见 本报告 §3 的"红证据"段落）

1. 预算改成 100 ms → `input_rtt_ms=600,600,600 budget=100`，三条 `first/second/third <= budget` 全红。
2. 去掉 `net.SetBaseDelayMs(kOneWayMs)` → `input_rtt_ms=2,2,2`、`[relay] 2,2`，下界断言（`second >= 600` / `rtt >= 1150`）红 —— 证明这两条用例真的在量链路成本。
3. 把 `attempt.reason = result.reason` 换成 `"连接超时"` → `[blocked] reason=连接超时`，`走下一级`/`打洞超时` 两条断言红。
4. 把 `supports=false` 的判定挪到"开 socket 之后" → `socket_opens=1` 红。

## 4. 夹具自身的两个坑（会让同类用例永远假绿）

1. `detail::SimSocket::RecvFrom` 在空轮询（timeout 0）时**推进 1 ms 假时钟**。于是"量往返"量到的是
   "轮了几次 × 1 ms"，与链路无关（本段一开始就撞到：打了 20000 轮才收到回包）。已改成：**非阻塞轮询不推进时间**。
2. 公网目的地（STUN 服务端、中继）被"跨 NAT 不可达"规则一并丢掉，于是 STUN 永远没有回包、中继永远收不到字节。
   规则本身（两台各自在 NAT 后面的机器不能直连）是对的，但**公网目的地从任何地方都可达**，这是打洞与中继存在的前提。
   已改成：只有"接收方也在**另一个** NAT 后面"时才判不可达。

## 5. 三端验证（本段实测）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **83/83 passed**（基线 82 + 新套件 `p2p_wiring`），88 s |
| MSVC 构建 | `CMAKE_BUILD_PARALLEL_LEVEL=1 NYCDESK_WIN_MEDIA_BUILD_DIR=D:/CapyData/build/nycd158 bash tools/build/build_win_media.sh` | **零告警**（`/W4 /WX`），产出 `nycdesk_host.exe` / `nycdesk_client.exe` |
| MSVC ctest | `ctest --test-dir D:/CapyData/build/nycd158 -E local_input` | **31/31 passed**（`local_input` 按设计 skip，所以是 31 不是 32） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 文件 up to date（schema_rev=24，**本段没有改 schema**） |
| 门禁 | `python tools/ci/runall.py` | 见 §5.1 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | 见 §5.1 |
| Android | `:app:testDebugUnitTest` | **本段没动 Android 源码**，没有新数字 |

### 5.1 dup 与门禁数字

第一版实测把 dup 顶到 **18511（cap 18441，headroom −70）** —— 超了 70 token。按 CREW「不许抬 cap、只能抽公共段」，
抽了三处**真正的重复**（不是把断言放宽）：

- 测试里 4 条用例同构的 setup → 一个 `Harness`；
- `PbxAddress` 与夹具的 `detail::MakeAddress` 同一个算式 → 只留夹具那份；
- `p2p_path.cpp` 与 `p2p_wiring.cpp` 各写一遍的 `Emit()` 与 `" → 走下一级（中继/直连）"` → 提到 `p2p_path.hpp`（`EmitPathLog` / `kNextLevelSuffix`）。

结果 **dup 18311 / cap 18440 / headroom +129（PASS，但在 200 的黄线之下）**，`input_digest=ebc66283052c`。
cap 公式与阈值一个字没改；`tools/ci/dup_baseline.json` 只是把本次实测写成新棘轮值，并按规矩重签了 `rules_guard`。

## 6. 未验证 / OPEN

1. **`UdpStreamConfig::rto_ms` 缺省 200 ms 对远程场景是错的**（产品缺陷，需要拍板）。用户现场单向 > 200 ms 时，
   RTO < RTT ⇒ 每一片都被当丢包重传、cwnd 退到 1。判据里我显式给 900 ms；正确做法是由打洞测得的 RTT 推导初值
   （例如 `max(200, 3×rtt)`）。改缺省值会影响所有自适应行为，属"动架构"，报 Captain 拍板。
2. **夹具的"第一轮反向传输"**：`StreamRoundTripMs` 的第 0 轮里，对端→本端的第一次投递要 20000 轮才到，而
   第 1..3 轮稳定 600 ms，且两端 `stats()`（`segments_sent/received`、`rx_waiting_for=1`）显示**两个方向都收到了**。
   所以这不是"数据没到"，而是本段还没定位的 `Recv` 交互。**它被显式记录而不是被藏掉**：热身轮单独打印
   `warmup_rtt_ms=20300 warmup_ok=0`，判据只量稳态三轮。下一段第一件事就是把它钉死。
3. **打洞只验证到"本机夹具 + 用户态 NAT"**：真机/公网打洞（5G↔家宽）`DEFERRED`，判据见 §7.3。
4. **TLS 跑在 UDP 通道上只到"结构上共用 session_tls"**：MinGW 侧没有 TLS 实现，所以判据用例量的是可靠流这一层
   （TLS 是每字节等价的记录层搬运）。MSVC 侧可以补一条 e2e。

## 7. 没做：Android（第 2 步）与它的线上契约

**用户真正的使用形态是"手机 5G ↔ 家里被控端"，所以第 2 步才是让用户受益的那一半。本段没开工 Android。**

下一段要写的 Kotlin（`apps/android/app/src/main/java/com/nycdesk/app/net/`）与必须逐字节对齐的契约：

1. **STUN 客户端**（RFC 5389 Binding Request/Response）：20 字节头（type `0x0001`、len 0、magic `0x2112A442`、12 字节 txid），
   解析 `XOR-MAPPED-ADDRESS`（type `0x0020`）。判对称型：向主端口与 port+1 各问一次，公网端口不同 = `AddresPortDependent`。
2. **打洞探测**（`udp_punch.hpp:10`）：`'N''Y''C''P' | version(1) | kind(1) | reserved(2) | ticket(8)`，kind 1=probe / 2=ack，
   **双向成立**的判据是两头都收到过 probe。预算 3 s、150 ms 一轮。
3. **可靠流**（`udp_stream.hpp:15`）：20 字节头、小端序：`u64 ticket | u32 seq | u32 ack | u32 ack_bits`，载荷 ≤ mtu−20（mtu 1200）。
   重传沿用原序号；累计 ack + 32 位 SACK。
4. **会话 TLS 在这条流上**：`Socket` 契约（全量发送/空 poll），pin 校验必须复用 `TlsPin.kt` 那一份。

建议的做法与任务书一致：**先按头文件契约写 Kotlin 单测（字节级向量）**，再用 host↔Android 假网络跑真字节互通。

### 7.1 真机三步验法（DEFERRED，交给用户）

1. 手机开热点或用 5G，PC 装新版宿主（`--via-signaling` + 信令主机上的 STUN 3478）。
2. 手机上连接，看日志里 `p2p_path=udp_punched peer=… rtt…`；面板链路行应显示实际路径。
3. 若出现 `p2p_path=udp_failed … → 走下一级`，把那一行原文发回来 —— 原因（对称型 / 全过滤 / 对端不支持）就在里面。

## 8. 下一步（按价值排序）

1. 定位 §6.2 的"第一轮反向传输"（它是"第一帧/第一次输入回显"的同类现象）。
2. Android Kotlin 侧（第 2 步）。
3. `UdpStreamConfig::rto_ms` 由测得 RTT 推导（需拍板）。
4. 主控端壳 `native/client/main.cpp` 接信令打洞（`ClientConfig::udp_punch` 已在，缺壳里那 30 行）。
5. 中继节点地理位置（不在本线程范围，用户决定）。

---

## 9. 追加（Captain 2026-12-05 裁决 1/2 + 新范围 4）

head 从 `6c1120d2` 前进到 `80a0e31d`，三件事：

### 9.1 裁决 1：RTO 按实测 RTT 自适应（`051e9813`）

- 打洞探测头把 `reserved(2)` 用成 `token(2)`：probe 带本轮 token、ack **原样回带** → 一条真实 RTT 样本（EWMA 1/8）。
  `PunchStats` 增 `rtt_ms` / `rtt_samples`。
- `DeriveInitialRtoMs(rtt)` = 2×RTT，夹在 **150 ms ~ 2 s**，没样本用地板 150 ms；在
  `PuncherImpl::TakeStream` 里落到 `UdpStreamConfig::rto_ms`（打洞是唯一知道 RTT 的一层）。
- 实测：注入 **150 / 300 / 600 ms 单向** → `rtt_ms = 309 / 609 / 1209`，`derived_rto = 618 / 1218 / 2000`
  （600 ms 时封顶，证明它跟着链路变，不是常数）。
- p2p_wiring 加两条断言把「推导结果真的落到这条流上」钉住：`punch_rtt_ms=610 stream_rto_ms=1220`；
  300 ms 单向 + 1% 丢包下 `retx=0 rto_fires=0`、`segs=8`、三轮往返 600 ms 全在预算内。
- 用例：`udp_stream_rto_derived_from_measured_rtt`（纯函数 7 档）、
  `udp_punch_rtt_sample_tracks_injected_delay`（三档延迟）。

### 9.2 裁决 2：`warmup_rtt_ms=20300` 的根因 —— **纯确认包占了序号**（`051e9813`）

`udp_stream.cpp` 发包侧用 `SendDatagram(nullptr, 0, now)` 发确认，`seq` 走缺省 0；接收侧不看载荷
长度就按 seq 记 —— 于是一条**确认包被当成「seq 0 的空片」**，`recv_next_` 从 0 跳到 1，对端真正的
第一片（seq 0）随后到达被判成重复丢掉。**字节流整体错位且不报错**（TLS 上表现为握手解不出来，或等一片永远不来的片）。

- 触发条件：一端在发出自己第一片**之前**先发过一条确认（回显 / 心跳 / ACK 都是这个顺序）——
  正是用户「第一次点击 / 第一帧永远到不了」的形状。
- 修法：接收侧对**零载荷片**直接 return（只改接收侧、不动线上格式；零载荷本来就不是字节流的一部分，
  老版本发的确认包同样零载荷 + seq 0，两端都安全）。
- 红证据：`udp_stream_ack_before_first_data_keeps_sequence` 反向那步 **`iters=900 got=0 waiting_for=1`**
  → 修好后 `299 got=4`；p2p_wiring 的 `warmup_rtt_ms` 从 **20300 / warmup_ok=0** → **600 / ok=1**，
  `segs` 从 43 → 8（那 35 条是补这个幻影空洞的）。
- **为什么以前没发现**：既有用例（`TransferBytes`、1 MiB 搬运）都是两端从第 0 毫秒同时发数据，
  seq 0 总在对方确认之前落地，这个错位永远轮不到发生。

### 9.3 新范围 4：移动事件按最新状态合并（`80a0e31d`）

- `apps/android/.../input/InputCoalescer.kt`（纯 Kotlin）：连续移动合并成一条（后到覆盖）；
  写队列满时**保留**最新那条下次重试（不产生第二条、也不丢）；非移动帧之前先 flush。
- `SessionClient`：`sendPoint` 走合并队列 + `drain`（每拍最多一条在途，**不等回显**）；
  `sendClick` / `sendRelease` / `sendWheel` / `sendRelative` 先 `flushPendingMoves()`（拖拽顺序不乱）。
- 4 条单测：1000 事件塌成 1 条且留最后坐标；一拍 5 个 × 1000 拍 → 发 1000 条而不是 5000 条、
  每拍发的是那一拍最新；写队列满保留重试；flush 顺序 `move→button→move→button`。

### 9.4 追加后的数字

| 项 | 结果 |
| --- | --- |
| Android `:app:testDebugUnitTest --rerun-tasks` | **899 通过 / 0 失败 / 2 跳过**（基线 895/0/2，+4） |
| MinGW ctest | **83/83** |
| MSVC | 零告警，ctest **31/31** |
| 门禁 | **10/10**，dup **18405 / 18475，headroom +70（黄色，PASS）**，`input_digest=f49a9916eee5` |
| 环境事实 | 本机 `./gradlew` 默认 JDK 11 会被 AGP 拒绝，必须 `JAVA_HOME="/c/Program Files/Java/jdk-17"` |

### 9.5 还没做

**第 3 条（Android/Kotlin 的 STUN + 打洞 + 可靠流）没开工**，契约仍按 §7。下一段第一件事是
「Kotlin 实现 ↔ native 实现真字节对接」：共享向量文件 + 两端各自的用例读同一份（不是两边各写一套自洽的假货）。

---

## 10. Android 侧第一增量（`9ca2d550`）：线上格式的 Kotlin 实现 + 跨语言金标

**这一步只做字节契约**（Captain：优先 Android；先做 native↔Kotlin 真字节互通）。

| 文件 | 内容 |
| --- | --- |
| `apps/android/.../net/P2pWire.kt`（新） | 20 字节可靠流头 + 16 字节打洞探测头的唯一编解码点；MTU 1200、单片载荷 1180 |
| `apps/android/.../net/Stun.kt`（新） | RFC 5389 Binding Request 编码 + Success Response 解析（XOR-MAPPED / OTHER-ADDRESS，4 字节对齐，IPv4，txid 必须匹配） |
| `tests/fixtures/p2p_wire_vectors.json`（新） | 金标向量：3 档流头 + 3 档探测头 + 1 条 STUN 请求 |
| `tests/native/p2p_wiring_test.cpp:p2p_wiring_wire_vectors_match_fixture` | native 侧读同一份文件断言 |
| `apps/android/.../P2pWireVectorsTest.kt` | Kotlin 侧读同一份文件断言（4 条） |
| `udp_stream.hpp:119` / `udp_punch.hpp` | 两个编码器抽成公共函数（被金标验的是实现自己用的那一份） |

**金标第一次跑就逮出一个真问题**：`udp_stream.hpp` 头注释写「小端序」，而实现
（`transport/be_wire.hpp` 的 `WriteU32/WriteU64`）是**大端**。Kotlin 第一版照文档写小端 →
native 侧 5 处断言红。已改：Kotlin 改大端、文档改大端并注明这处更正。
这条正是「两边各写一个自洽的假实现」与「共用一份金标」的差别 —— 否则它会等到真机上
表现为「打洞不通 / TLS 握手解不出来」。

数字：Kotlin `P2pWireVectorsTest` **4/4**；native `p2p_wiring_wire_vectors_match_fixture` 绿。

### 还没做的（下一增量，按此顺序）

1. Kotlin `StunProbe`：真 UDP socket 上发 Binding Request、拿 srflx、向 3478/3479 各问一次判映射行为。
2. Kotlin `PunchLoop`：probe/ack + peer-reflexive 学地址 + 3 s 预算（与 native 状态机同一口径）。
3. Kotlin `UdpStream`：20 字节头、SACK、RTO（**初值由实测 RTT 推**，`DeriveInitialRtoMs` 同一公式）。
   注意 §9.2 的教训：**纯确认包不占序号**（零载荷片直接忽略）。
4. `SessionClient` 接线：打洞成功 → `path=udp_punched` + 面板显示实际路径与 RTT；
   失败 → 回落 TCP/中继并打印 `path=udp_fallback reason=…`。
5. pin/TLS：Android 侧已有一份 `TlsPin`，新通道必须复用它（不许复制一份校验逻辑）。

---

## 11. 门禁修复（`39de92b8`）：dup 由红转绿，且根因是"同一个转换写了两遍"

**红证据（原文）**：

```
FAIL dup [fail] ratio=0.01504 threshold=0.03 files=834 tokens=18581/1235442
     cap=18532(ratio) headroom=-49 ...
```

**根因**（`dupcheck.py --json` 的 `matches` 直接指出）：

```
{"a": ".../net/P2pWire.kt:41", "b": ".../net/Stun.kt:30", "tokens": 88}
```

`P2pWire.kt` 与 `Stun.kt` 各写了一份大端 u32 读写。我第一版修法是去动 native 测试的 hex lambda
（换成 `nycdesk::HexLower`），**headroom 只从 −49 走到 −54 —— 方向对但打偏了**：真正吃量的是 88 token 那一对。
这也说明一件值得记的事：**dup 红的时候不要凭直觉找"我最新写的文件"，要看 `matches` 点名的窗口。**

**修法**：

| 文件 | 改动 |
| --- | --- |
| `apps/android/.../net/P2pWire.kt:34-50` | `putU32BE/getU32BE/putU64BE/getU64BE` 由 `private` 改 `internal`（成为唯一一份大端 u32 编解码） |
| `apps/android/.../net/Stun.kt` | 删掉自己那份 `getU32BE`，改调 `P2pWire.getU32BE`；只保留 STUN 特有的 u16 与 4 字节对齐逻辑 |
| `tests/native/p2p_wiring_test.cpp` | 本地 `hex` lambda 改为 `nycdesk::HexLower`（`common/hex.hpp` 那一份） |

**绿证据（原文）**：

```
PASS dup [yellow] ratio=0.014902 threshold=0.03 files=834 tokens=18409/1235304
     cap=18530(ratio) headroom=121 blocks=10
```

三数：`dup 18409 / cap 18530 / headroom +121`，`input_digest=2cf0be837d07`。
**+121 仍在黄区（CREW 规定 <200 要说明）**：剩余 top 重复全在平台层既有代码
（`socket_win.cpp` × `socket_linux.cpp` 三段 84–98 token），不在本任务书路径内，不是我该动的文件。
下一批 Android 主体直接复用现成的 `P2pWire`/`Stun` 编码器与测试夹具，不新增一份编码逻辑。

按规程重签：`--update-baseline`（`dup_baseline.json`）+ `rules_guard.py --update-lock --why "…"`（`rules.lock.json`）。
**未改 cap 公式、未删任何断言。**

### 修完后的全量验证（同一棵树 `39de92b8` 的父提交内容 + 本提交只动上面三个文件）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| Android | `JAVA_HOME=jdk-17 ./gradlew :app:testDebugUnitTest --rerun-tasks` | **903 通过 / 0 失败 / 2 跳过**（基线 895，+8 = `InputCoalescerTest` 4 + `P2pWireVectorsTest` 4；本线程早前报的 899 是中间数，以本轮 903 为准） |
| MinGW | `ctest --test-dir ../build/ci/common-mingw-debug -E local_input` | **83/83**（88–90 s） |
| 门禁 | `runall.py` | **10/10 PASS**（dup 黄） |
| 自检 | `runall.py --selftest` | **44/44** |
| 协议 | `gen.py --check` | 12 文件 up to date（`schema_rev=24`，55 消息，34 错误码） |

MSVC 见 §5 的更新（`/W4 /WX` 全量构建 46/46 目标，零告警；ctest 结果见提交后实测）。
