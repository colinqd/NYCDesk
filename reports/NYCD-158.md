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

---

# 阶段二（Android 主体）：`feat/NYCD-158b-android-p2p`，起点 main `19b40fb6`

Captain 裁决：Android 是第一优先，从合并后的 main 重开 worktree（`C:\Users\DHL\.capy\work\nycd158b\repo`），
不再往旧分支加提交。执行顺序 `StunProbe` → `PunchLoop` → `UdpStream` → `SessionClient` 接线，每段单独汇报、
每条判据附"怎么让它红过"。

## 12. `StunProbe`：映射探测（本段的全部代码）

`apps/android/app/src/main/java/com/nycdesk/app/net/StunProbe.kt`（新）

| 组成 | 为什么 |
| --- | --- |
| `StunTransport` 接口 | 生产是 `SocketTransport`（包在**打洞要用的那同一张 socket** 上：NAT 映射按 socket 算，探测换一张就等于换个公网端口）；单测是假传输，能把重传/txid 错配/发不出去这些真机偶发路径钉死 |
| `NatMapping` 枚举 | 名字与 `protocol/schema/protocol.toml:307` 的 `NatMapping` 逐字一致（`PunchEndpoint.mapping` 上报的就是这些串） |
| `StunProbe.probe()` | 先问 srflx，再打第二目标；两次公网 `ip:port` 相同 → `EndpointIndependent`，不同 → `AddressPortDependent`；第二目标没回包时**保留映射、行为报 `Unknown`**（不许猜成锥型） |
| `secondTarget` 参数 | 自建 STUN 常常只开一个端口（实测 `100.27.204.28:3479` 无回包），此时换一个**不同 IP** 的第二目标是同样有效的判据（对称型会在两个目标上给出不同端口） |
| 失败原因 | 一律带目标地址与次数（`STUN 无回包（host:port，第 2/2 次，每次 500ms）`）；未配置时报"未配置 STUN 服务器地址"，**不发包、不说成网络故障** |

与 native `ProbeReflexiveAddress` 的两处**刻意差异**（都在注释里写明理由）：

1. **重传 2 次**（native 一次）。实测链路上 1% 丢包就足以让单次探测失败，而"丢了一个包"被报成
   "你的网络不支持打洞"是最不该发生的误判。
2. **逐字节校验 txid**（native `QueryStun` 不校验）。打洞阶段会同时问多个目标，一条迟到的回包被当成
   另一个目标的答案，就会把映射行为判反 —— 锥型判成对称型会白白放弃一条能走的直连。

**开口项（不是本线程任务书路径，未改）**：`native/common/src/transport/udp_punch.cpp` 的 `QueryStun`
不比对 txid，与上面第 2 条是同一个缺陷。多目标探测接上线之后它会真的咬人，建议下一批一并修（或由我修，需 Captain 一句）。

## 13. `StunProbe` 的判据与红证据

`apps/android/app/src/test/java/com/nycdesk/app/net/StunProbeTest.kt`（新，**12 条**，全绿）。
回包字节在测试里**独立编码**（`successResponse`/`xorAddress`）：生产侧只有解析器，若测试复用生产编码路径，
解析器的偏移写错也照样绿。

| 判据 | 怎么让它红过（实测原文） |
| --- | --- |
| `foreignTransactionIdIsIgnored` | 把 `Stun.parseBindingResponse(..., expectedTxid = id)` 的 `expectedTxid` 改成 `null` → `org.junit.ComparisonFailure: expected:<[203.0.113.5]> but was:<[198.18.0.1]>`（冒名回包被当成答案） |
| `addressPortDependentWhenPortsDiffer` | 把判据改成永远锥型 → `AssertionError: expected:<AddressPortDependent> but was:<EndpointIndependent>` |
| `otherAddressWinsOverPortPlusOne` | 把 `firstResult.other` 那一支删掉 → `ComparisonFailure: expected:<[203.0.113.9:4000]> but was:<[test.stun.invalid:3479]>` |
| `retriesOnceWhenFirstAttemptTimesOut` | 把循环改成 `0 until 1`（不重传）→ `AssertionError: STUN 无回包（test.stun.invalid:3478，第 1/2 次，每次 500ms）…` |
| `noReplyNamesTheTargetAndAttempts` | 把原因换成固定串"STUN 超时" → `AssertionError: STUN 超时` |
| `explicitSecondTargetWins` | 把 `secondTarget?.let { … }` 那一支删掉 → 第二个包打到 `test.stun.invalid:3479`，两条断言红 |
| `malformedSecondTargetIsReported` | 删掉 `port !in 1..65535` 那一支 → `transport.sent.size` 变成 2（真去发了） |
| 其余 5 条（锥型/端口相关/port+1 退回/未配置/发不出去/第二目标缺失） | 每次改坏都只影响自己那一条，红点在上表同名的断言上 |

## 14. 真网实测：这台机器**能打洞**（锥型 NAT）

live 用例 `StunProbeLiveTest`（默认 `assumeTrue` 跳过，不依赖外网的构建）：

```
NYCDESK_STUN_LIVE=<host:port> [NYCDESK_STUN_LIVE_SECOND=<host:port>] \
  ./gradlew :app:testDebugUnitTest --tests '*StunProbeLiveTest*'
```

**实测 1**（Captain 给的 `100.27.204.28:3478`，第二目标走服务端缺省 = 同 IP `3479`）：

```
LIVE_STUN target=100.27.204.28:3478 local=0:0:0:0:0:0:0:0:49390 ok=true mapping=Unknown rtt_ms=237
 second=100.27.204.28:3479 detail=srflx=58.58.42.170:49390 second=100.27.204.28:3479 mapping=Unknown
 （第二目标无回包，映射行为不明：STUN 无回包（100.27.204.28:3479，第 2/2 次，每次 500ms）：未开端口/被防火墙拦/地址写错）
```

→ 映射拿到了：**公网 `58.58.42.170:49390`，本机端口也是 `49390`（端口保持）**；到这台美东机器的 STUN RTT **237 ms**。
→ 但 `3479` 没有服务：**服务器只开了 3478 一个 STUN 端口**，所以"同 IP 换端口"这条判据在这台机器上用不了。

**实测 2**（第二目标换成 `stun.l.google.com:19302`，两个不同 IP）：

```
LIVE_STUN target=100.27.204.28:3478 local=0:0:0:0:0:0:0:0:62274 ok=true mapping=EndpointIndependent rtt_ms=245
 second=stun.l.google.com:19302 detail=srflx=58.58.42.170:62274 second=stun.l.google.com:19302
 second_srflx=58.58.42.170:62274 mapping=EndpointIndependent rtt=245ms
```

→ **两个不同 IP 的 STUN 看到的是同一个公网 ip:port（`58.58.42.170:62274`）= `EndpointIndependent`（锥型）**。
这条结论直接决定打洞值不值得做：本机 NAT 不是对称型，**对端按 srflx 打过来是能到的**。
（这也正是 native 侧 `kSymmetricToSymmetric` 判死不成立的那一半前提 —— 现在有实测数字了。）

**要用户/服务端配合的一条**：自建 STUN 若只开一个端口，标准判据（`OTHER-ADDRESS` / 同 IP `port+1`）就失效，
客户端必须显式给第二目标。建议服务端按 `internal/stun` 的设计同时绑 `3478` 与 `3479`（或在回包里带
`OTHER-ADDRESS`），这样换节点只需改地址，不用再教用户填第二个目标。

## 15. dup 门禁（本阶段新增两个文件之后）

```
PASS dup [yellow] tokens=18541/1238684 cap=18580 headroom=+39  （input_digest=b4be58b0df6c）
```

三数如实报：`dup 18541 / cap 18580 / headroom +39` —— **+39 是黄区下限，不是"宽裕"**。
新文件本身没有出现在 top-10 重复窗口（`matches` 里没有 `StunProbe*`），吃量的是它们带来的总量增长。
下一批（`PunchLoop`/`UdpStream`）开工前必须先补余量，否则第一版就会红。可用的手段按代价排序：

1. 把 `StunProbeTest` 的假时钟/回包编码抽成 `app/src/test/java/com/nycdesk/app/net/` 下的共享夹具，
   供 `PunchLoop`/`UdpStream` 的用例复用（这三个阶段用的是同一种"脚本化 UDP 收发"）；
2. 平台层既有的三处重复（`socket_win.cpp` × `socket_linux.cpp` 98/84/84 token）与两处 Android 用例
   文件头（`FileSenderTest` × `FileTransferControllerTest` 91 token）是当前最大的存量；
   **不是本线程负责的文件**，要不要动请 Captain 定。

## 16. `PunchLoop`：打洞状态机（Android 侧），与 native 同口径

`apps/android/app/src/main/java/com/nycdesk/app/net/PunchLoop.kt`（新）

| 组成 | 与 native 的对应 |
| --- | --- |
| 16 字节探测包（`NYCP`\|ver\|kind\|token\|ticket） | `P2pWire.encodePunchDatagram`（同一份金标向量钉着） |
| 目标集 = srflx + 对端自报本机端口 + 学到的 peer-reflexive（封顶 `maxTargets=4`） | `PuncherImpl` 构造器 |
| 判死优先于发包：`localMapping == AddressPortDependent && peer.mapping == AddressPortDependent` | 同一分支，**一条包都不发、0ms 都不耗** |
| 双向成立 = 收到过 probe **且** 收到过 ack，且 ack 来源必须在目标集里 | 同一判据 |
| 150ms 一轮、3s 预算、失败原因带"几轮/几个目标/收到几条" | `PunchConfig` 与 `Fail(kTimeout)` 的数字 |
| token 环形历史（16）+ EWMA(1/8) 记 RTT → `initialRtoMs = deriveInitialRtoMs(rtt)` | `kTokenHistory` 与 `NoteRttSample` |

**测试逮出来的一个真 bug（不是断言问题）**：`run()` 一开始用 `step(0)` 推进 —— 收包等待为 0 时
时间根本不前进，状态机永远越过不了 3s 的 deadline，8 条用例全卡在 `expected Punched but was Probing`。
改成按 `recvPollSliceMs`（20ms，与 native `RunPunch` 同值）等待之后才正确。这条记在这里是因为
**如果只在真机上跑，它会表现为"打洞永远不结束"**，而单测里表现为 8 条一起红 —— 后者便宜得多。

## 17. `PunchLoop` 的判据与红证据（11 条，全部实测改坏就红）

| # | 判据 | 改坏方式 → 红的原文 |
| --- | --- | --- |
| R1 | `symmetricToSymmetricIsJudgedDeadBeforeAnyPacket` | 删掉构造器里的对称×对称分支 → `AssertionError: expected:<Failed> but was:<Probing>` |
| R2 | `ackAloneIsNotEnough` | `gotProbe && gotAck` 改成 `gotAck` → `expected:<Failed> but was:<Punched>`（只回 ack 的对端被当成打通） |
| R3 | `peerReflexiveAddressIsLearnedAndAcked` | 去掉"学到陌生来源地址"那一支 → `expected:<Punched> but was:<Failed>` |
| R4 | `foreignTicketIsDropped` | `decodePunchDatagram(..., expectedTicket = ticket)` 传 null → `必须记入 dropped：0` |
| R5 | `ackFromUnknownAddressDoesNotCount` | 去掉 `if (from in targets)` → `expected:<Failed> but was:<Punched>` |
| R6 | `learnedTargetsAreCapped` | 去掉 `targets.size < maxTargets` → `expected:<4> but was:<8>` |
| — | `coneToConePunches` / `unsupportedPeerFailsFast` / `peerWithoutAddressFailsFast` / `timeoutCarriesDiagnostics` / `initialRtoFollowsMeasuredRtt` | 分别钉住"锥型↔锥型打通 + 真实 RTT"、"不支持"、"没地址"、"超时带数字"、"RTO 跟 RTT 走" |

R5 第一版**没红**（改坏后仍绿）：因为那条用例里 ack 来自陌生地址、但 probe 也没到目标地址，
`gotProbe` 本身就是 false，删掉收件人条件也判不出差别。重写成"probe 从目标地址来、ack 从陌生地址来"
才真正隔离这条规则。**这正是"每条断言都要亲手试红"的价值：试不红的断言在守着一件不存在的事。**

## 18. native `QueryStun` 的事务 ID 校验（Captain 裁决 1）

- `native/common/include/nycdesk/transport/stun.hpp`：`StunBindingResult` 增加 `transaction_id[12]`
- `native/common/src/transport/stun.cpp`：解析时把头部 8..20 原样带出
- `native/common/src/transport/udp_punch.cpp`：`QueryStun` 里 `memcmp(transaction)` 不一致就 `continue`
- `tests/native/udp_punch_test.cpp:udp_stun_late_reply_from_first_target_is_ignored`：
  脚本 socket 让**第一个目标的迟到回包先落进第二个目标的窗口**，第二个目标的真实映射是 50001（与 50000 不同 → 端口相关型）

**红→绿原文**：

```
# 删掉那句 memcmp
FAIL udp_stun_late_reply_from_first_target_is_ignored
  CHECK 失败: probe.mapping == NatMapping::AddressPortDependent
# 加回去
用例 4 个，失败 0 个
```

MinGW 全量 ctest **83/83**（含这条新用例）。

## 19. `UdpStream`：可靠有序流（Android 侧），与 native 同口径

`apps/android/app/src/main/java/com/nycdesk/app/net/UdpStream.kt`（新）

| 组成 | 与 native 的对应 |
| --- | --- |
| 20 字节头：`ticket\|seq\|ack\|ack_bits`（大端） | `P2pWire.encodeStreamHeader`，被跨语言金标钉在 native 字节上 |
| 分片 ≤ mtu−20（缺省 1180），重传沿用原序号 | `payload_per_segment_` |
| 累计 ack + 32 位 SACK 位图（bit0 = ack+1）；SACK 只标已确认、释放只从队首连续进行 | `HandleAck` |
| RTO 超时：cwnd→1、ssthresh 减半、RTO×2 封顶 3s；有进展就恢复初值 | `MaybeRetransmit` |
| 三个重复确认 → 快速重传队首 | `kFastRetransmitDupAcks = 3` |
| 初值 cwnd 10 / ssthresh 64 / 上限 256 | 同值 |
| 收：乱序缓冲 ≤ 96 片、重复片只更新确认位图、**零载荷 = 纯确认不占序号** | `HandleDatagram` 的 NYCD-158 根因修复 |

有两处刻意比 native 更严：`txUnacked` 只数**未确认**的片（native 的窗口限流也是这么数的，
但 stats 里原来数的是在途集合大小，被 SACK 标过却因空洞未能释放的片会被算成"还满着"）；
`peer` 会跟着最近一条合法数据报的来源更新（NAT 重映射后回包才不会打不回去）。

## 20. `UdpStream` 的判据与红证据（11 条，9 条实测改坏就红）

| # | 判据 | 改坏方式 → 红的原文 |
| --- | --- | --- |
| U1 | `zeroPayloadAckDoesNotConsumeSequence` | 删掉 `if (payloadSize <= 0) return` → `expected:<HELLO> but was:<null>`（确认包占掉了 seq 0，真数据被判重复丢掉） |
| U2 | `outOfOrderSegmentsAreReassembled` | 不缓冲乱序片 → `expected:<HELLO-[WORLD]> but was:<HELLO-[]>` |
| U3 | `sackMarksAheadSegmentsAsReceived` | 不认 ack_bits → `SACK 之后只剩序号 1 该在途 expected:<1> but was:<3>` |
| U4 | `rtoFiresOnlyAfterTimeAdvances` | 收包不按切片等待（等价 `step(0)`）→ `RTO 到期必须重传：0` |
| U5 | `threeDuplicateAcksTriggerFastRetransmit` | 去掉快速重传分支 → `expected:<1> but was:<0>` |
| U6 | `foreignTicketIsDropped` | 不校验票 → `expected null, but was:<[B@…>`（上一场会话的残留被交付） |
| U7 | `progressRestoresBackedOffRto` | 有进展不恢复初值 → `expected:<200> but was:<400>` |
| U8 | `windowLimitsInFlightAndAdvancesOnAck` | 去掉 cwnd 限流 → `expected:<10> but was:<12>` |
| U9 | `peerFollowsSenderAddress` | 不跟来源地址 → `expected:<PunchAddress(198.51.100.1, 3478)> but was:<PunchAddress(203.0.113.77, 51000)>` |
| — | `initialRtoFollowsPunchRttNotAConstant` | 裁决 1：`deriveInitialRtoMs(600) == 1200`、`(40) == 150`，且流内 `currentRtoMs` 分别 1200/150（不是常量 200） |
| — | `handcraftedHeaderBytesAreUnderstood` | 20 字节头**逐字节手写**（不经过任何编码器）也能被正确解析 —— 这一条防的是"编解两端自洽" |

**关于"两端自洽"的防法**（Captain 要求 1）：编对端数据报用的是 `P2pWire.encodeStreamHeader`，
而这一份编码器本身被 `tests/fixtures/p2p_wire_vectors.json` 钉在 native 的字节上（两条用例、
同一份文件）；另外 U11 手写头部字节，绕过编码器直接验收包路径的偏移。

**时间纪律**（Captain 要求 2）：U4 证明"不前进就永不触发"，U5 与 U7 分别在"只有重复确认"
与"退避之后又有进展"两条时间轴上验证；`ScriptedIo` 在没有回包时按等待窗口推进假时钟，
所以这三条都不依赖真 sleep。

## 21. `SessionClient` 接线（阶段二最后一块）

### 21.1 新文件与职责

| 文件 | 职责 |
| --- | --- |
| `net/P2pChannel.kt` | STUN → 打洞 → 可靠流 → **一个 `Socket`**（`P2pSocket`）。失败分级见 §21.2 |
| `net/P2pChannel.kt:PathSpeed` | "UDP 到底快了没有"的自检：`udp_rtt` vs 基线（信令 RTT），**没有基线就不许声称更快**（`faster=null`） |
| `net/PunchExchange.kt` | `punch_offer(113)` / `punch_reply(114)` 交换（对端已 offer / 还没 offer / 声明不支持 三条分支） |
| `protocol/Msg.kt` | 新增 113/114 常量、`Msg.punchOffer()`、`Reply.Punch`/`Reply.PunchReply`、`PunchEndpoint`（字段名与 schema 逐字一致） |
| `net/SessionClient.kt` | 构造参数 `udpOffer`；`openTransport()` 先试打洞，失败回落原路径；`viaUdpPunched`/`udpPunchRttMs`/`udpPathLine`/`udpFallbackLine` |
| `net/SessionChannel.kt` | `open`/`openPlanned`/`connectPinned` 透传 `udpOffer`（null = 既有路径一行未改） |
| `MainActivity.kt` | `buildUdpOffer()`（STUN 目标 = 信令服务器自身 UDP 3478；票据由主控端生成；`onProbed` 里做端点交换）+ 面板追加 `sessionUdpLine` |

### 21.2 失败分级（Captain 硬要求）

`reason=` 是**稳定词**，`detail="…"` 是人读的一句：

| stage | reason | 谁产生 | 用户该做什么 |
| --- | --- | --- | --- |
| `config` | `stun_not_configured` | 没配置 STUN 地址 | 改配置 |
| `stun` | `stun_unreachable` | 探测无回包（**新节点 119.166.153.113 现在就是这一档**） | 去服务器开 UDP 3478 |
| `stun` | `stun_failed` | 建 socket/解析等异常 | 看 detail |
| `punch` | `punch_symmetric` | 两端端口相关型 | 只能走中继 |
| `punch` | `punch_peer_unsupported` / `punch_peer_no_address` | 对端声明不支持 / 没端点 | 升级对端 |
| `punch` | `punch_timeout` | 3 秒预算用尽（原因带轮数/目标数/收到几条） | 看 detail |
| `tls` | `tls_handshake` | 洞通了但流上 TLS 没成（**只有连接类失败**才回退 TCP；身份类错误原样抛，见 NYCD-34） | 看 detail |

### 21.3 面板那一行长什么样

```
P2P TLS · pin 已校验 100.27.204.28:8443 · path=udp_punched rtt=37ms srflx=58.58.42.170:62294
    mapping=EndpointIndependent rto=150ms udp_rtt=37ms baseline=245ms gain=6.6x · SRP-6a 已验
```

打洞没成时同一位置换成：

```
… · path=udp_fallback stage=stun reason=stun_unreachable stun=119.166.153.113:3478
    detail="STUN 无回包（119.166.153.113:3478，第 2/2 次，每次 500ms）：未开端口/被防火墙拦/地址写错"
```

### 21.4 判据

| 判据 | 内容 | 怎么让它红过 |
| --- | --- | --- |
| `P2pChannelTest.punchesAndCarriesBytesBothWays` | 三段串起来：探测→打洞→流，**双向真的搬了字节**（写 PING、读 PONG） | 把 `UdpStream` 的 ticket 换成 `TICKET+1` → 对端回的包被判外来，读超时 |
| `…stunFailureIsGradedAndStopsBeforePunching` | STUN 不通 = `stage=stun reason=stun_unreachable`，且**一个打洞包都不发** | 删掉 `if (!stun.ok)` 分支 → stage 变 punch、探测包出现 |
| `…symmetricToSymmetricIsGradedPunchWithItsOwnReason` | 实测端口相关型 = `reason=punch_symmetric`，不耗满预算 | 删掉判死分支 → 变成 `punch_timeout`，原因断言红 |
| `…missingStunIsGradedConfigWithoutOpeningSocket` | 没配置 = `reason=stun_not_configured`，**连 socket 都不建** | 删掉空地址分支 → `opened` 变 1 |
| `…speedVerdictDoesNotClaimWithoutABaseline` | 没基线不许声称更快（`faster=null`）；37 vs 890 → `gain=24.1x` | 把无基线分支改成返回 true |
| `PunchExchangeTest.matchedReplyYieldsPeer` | 对端已 offer 时一次 `punch_reply` 就够 | 删 `matched` 判据 |
| `…unmatchedReplyKeepsWaitingForForwardedOffer` | `matched=false` 继续等 113 转推 | 把 `continue` 改成失败 |
| `…unsupportedPeerFailsImmediatelyWithItsOwnReason` | `supports=false` 立刻失败（不耗预算） | 删 `!peer.supports` 分支 |
| `…timeoutNamesWhatWasMissing` | 超时要说"对端没有报 endpoint" | 换成固定串"连接超时" |
| `…signalingErrorSurfacesCode` | 信令拒绝的 code/message 原样带出 | 删 `Reply.Error` 分支 |
| `…endpointRoundTripsThroughTheWire` | `Msg.punchOffer` → `Reply.parse` 字段逐个相同 | 把 `observed_port` 写成驼峰 → 读回 0 |

### 21.5 已知的 schema 缺口（不是本线程能改）

`struct.PunchEndpoint` 只有 `local_port`、**没有本机地址**，而 native 的 `PunchPeer.local` 是完整
`UdpAddress`。所以"两台机器在同一个 NAT 后面，只有本机那条路能通"这一支目前在 Android 上无法使用
（我把 `peerLocal` 置空，只用 observed）。补 host 需要动 schema（`local_addr`），属扩协议，报 Captain。

## 22. 存量去重：`socket_win` × `socket_linux`（Captain 授权）

原始三块：**98 / 84 / 84** token（`socket_linux.cpp:224 × socket_win.cpp:203`、`:87 × :75`、`:122 × :106`）。

**做法**：把"两端逐行相同、只差句柄/长度类型"的那几步抽进新头
`native/common/include/nycdesk/transport/net_socket_ops.hpp`：

| 抽出来的 | 收进来的判据 | 两边怎么用 |
| --- | --- | --- |
| `BindAndQueryPort<Handle, Length>` | bind → getsockname → ntohs，逐行相同 | `BindAndQueryPort<SOCKET, int>` / `<int, socklen_t>` |
| `SendToRaw<Handle, Length>` | sendto，唯一差异是 flags（POSIX 要 `MSG_NOSIGNAL`） | 同上，flags 作参数 |
| `ListenAndQueryPort<Handle, Length, CloseFn>` | bind → listen → getsockname → 交出句柄（**共同尾巴**） | 各自做完自己的选项那一步再进来 |

**没抽的两步，理由不是我懒，是 `net_platform.hpp` 头注释里已经写过的判断**：

> 表里**没有**的两步是平台语义确实相反的：监听端口（POSIX 的 SO_REUSEADDR 只解决
> TIME_WAIT 重绑，Windows 必须用 SO_EXCLUSIVEADDRUSE 否则端口可被抢绑）与带超时建连
> （Linux 常驻非阻塞，Windows 建连成功后回到阻塞模式 + select）。把这两步硬合成一个
> 算法需要一个「建连后是否回阻塞」这类平台开关 —— 那是伪抽象的开始。

我照这条判断只合并了**尾巴**（顺序与语义都不变），把"怎么建 socket、建连后回不回阻塞"
留在各自平台文件里。剩下那一块 84 token 就是 `ConnectTcp` 的差异段，**故意留着**。
要强行合并，我需要一个 `restore_blocking` 之类的开关，那正是上面这段注释否掉的东西 ——
Captain 若仍要求，我照做，但会在代码里留一句"这是被否过的伪抽象，理由见 §22"。

**数字**：

```
之前 dup 18399 / cap 18764 / headroom +263（SessionClient 接线之后）
现在 dup 18313 / cap 18764 / headroom +451（input_digest=2a664b805fa2）
```

**验证**（这次三端都真的编了）：

| 项 | 命令 | 结果 |
| --- | --- | --- |
| Windows | `tools/build/build_win_media.sh`（`/W4 /WX`） | 零告警，30/30 目标 |
| Windows 测试 | `ctest --test-dir D:/CapyData/build/nycd158b -E local_input` | **31/31** |
| **Linux** | WSL Ubuntu-22.04：`g++ -std=c++17 -fsyntax-only -Wall -Wextra -Wpedantic -Werror linux_media/socket_linux.cpp` | `LINUX_OK`（**首次做到真 Linux 编译**；只到语法/类型层，未链接未运行） |
| MinGW | `ctest --test-dir ../build/ci/common-mingw-debug -E local_input` | **83/83** |
| 门禁 | `runall.py` | **10/10** |

Linux 这一列以前是"未验证"：这台机器只有 MinGW/MSVC。本机有 WSL Ubuntu-22.04 + g++ 11.4，
所以这轮把 `socket_linux.cpp` 真的编了一遍（`-Werror` 下干净）。**它不等于"Linux 端到端跑过"**：
没链接、没跑 linux_media 的测试 —— 那需要 X11/OpenSSL 依赖与整套 run-ci，仍属 DEFERRED。

## 23. STUN 目标可独立配置（Captain 裁决 3）

现场：用户把服务器跑在手机上暴露到公网，**TCP 8443 通、UDP 3478 没开**（实测 `stun_unreachable`）。
"STUN 只能取信令主机:3478"这条缺省等于断掉了用户自测打洞的唯一路径。

| 位置 | 改动 |
| --- | --- |
| `EndpointConfig.Endpoint` | 新增可选 `stun: PunchAddress?`，配置写法 `"stun": "100.27.204.28:3478"` |
| `EndpointConfig.parseStun` | 格式错**当场报错**（不许猜："猜错的后果是静默 stun_unreachable，用户会去查网络"） |
| `net/StunTargets` | `resolve(configured, signalingHost)`：配置优先、缺省回落；`describe()` 标 `(config)` / `(default)` |
| `MainActivity.buildUdpOffer` | STUN 目标来自 `endpoint.stun`，缺省信令主机 + 3478 |
| `P2pChannel` 成功行 | 加 `stun=host:port`；面板再追加 `StunTargets.describe(...)` |

面板（信令走手机节点、STUN 走另一台）：

```
… · path=udp_punched rtt=37ms stun=100.27.204.28:3478 srflx=58.58.42.170:62294 mapping=… · stun=100.27.204.28:3478(config)
```

判据 `StunTargetsTest` 5 条（全绿）：
`configuredStunWinsOverSignalingHost`（Captain 的验收原话）/ `absentStunFallsBackToSignalingHostAndDefaultPort` /
`malformedStunIsRejectedWithAClearMessage` / `invalidConfiguredTargetFallsBack` / `punchedLineNamesTheStunTarget`。

## 24. schema_rev 25：`PunchEndpoint.local_addr`（Captain 立项）

**为什么必须加**：家宽里两台机器在**同一个 NAT 后面**时，observed 是同一个公网 IP 的不同端口，
互相打过去会绕回 NAT 再被丢；只有"本机地址 + local_port"那条路能通。rev 24 的端点里没有地址字段，
这一支在任何一端都写不出来。

- `protocol/schema/protocol.toml`：`local_addr = { type = "string" }`（**可选**，空串 = 没有本机候选）+ rev 注释
- `protocol/schema/errors.toml`、`protocol/profiles.toml`：三份事实源同步 rev 25
- `python protocol/codegen/gen.py`：**12 文件重新生成**（`gen.py --check` 12 up to date, schema_rev=25）
- `tools/ci/rules.toml`：`schema_rev_max 24 → 25`，理由写在条目里（上限随 schema 走，不是质量线；
  `dup` / `ratio` / `metrics` 一个没动），按规程 `rules_guard --update-lock --why` 重签
- native `ToPunchPeer`：**端点自带 local_addr 时以它为准**，老对端不发才退回调用方从候选里带的地址
- native `MakePunchEndpoint`：本机地址有效时一并写进 `local_addr`
- Go 信令：日志加 `local_addr=%t`（只报有没有，**地址不进日志**，与 observed 同一口径）
- Kotlin `PunchEndpoint`：`localAddr` + `toJson/fromJson`；`MainActivity` 把对端的 `local_addr/local_port`
  填进 `PunchPeer.local`

判据（全绿）：

| 判据 | 内容 | 怎么让它红过 |
| --- | --- | --- |
| `p2p_wiring_endpoint_maps_both_directions` | 往返无损：`local_addr` 优先于调用方候选；rev 24 老对端仍按候选地址走；两者都空则 local 为空 | 把 `ToPunchPeer` 里的 `local_host` 换回 `peer_local_addr` → `strcmp(peer.local.host, "0.0.0.0")` 红（本轮实测过，见下） |
| `PunchLoopTest.localCandidateCarriesThePunchWhenObservedIsFiltered` | observed 方向被 NAT 回环丢掉、只有本机地址回包时**仍能打通**，且打中的是那条路 | 删掉构造器里 `targets += peer.local` → `expected:<Punched> but was:<Failed>` |
| `PunchLoopTest.absentLocalAddressFallsBackToObservedOnly` | 老对端不发 local_addr：只打 observed，目标集 1 个 | 判据只看端口不看地址为空 → 目标集 2 个，红 |
| `PunchExchangeTest.endpointRoundTripsThroughTheWire` | `local_addr/local_port` 走一遍 JSON 逐字回来 | 把 `local_addr` 写成驼峰 → 读回空串，红 |

**过程中的一条真教训**：我第一版 `ToPunchPeer` 的改动**没打上去**（python 替换的 `'\0'` 转义没命中），
而 `MakePunchEndpoint` 那半改上去了 —— 于是测试红在"local 从哪来"，我一度以为是生成结构体字段名的问题。
真正定位它的动作是把断言拆成 `valid() / strcmp(host) / port` 三条平写：`valid()` 绿、`strcmp` 红，
立刻说明"local 有值但来自另一条来源"。**断言拆细不是为了好看，是为了让红的形状能指认原因。**

## 25. 本轮全量验证（schema_rev 25 + STUN 配置）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| Android | `:app:testDebugUnitTest --rerun-tasks`（JDK 17） | **957 通过 / 0 失败 / 3 跳过**（950 → +7：StunTargets 5 + PunchLoop 2） |
| MinGW | `ctest --test-dir ../build/ci/common-mingw-debug -E local_input` | **83/83** |
| MSVC | `tools/build/build_win_media.sh`（`/W4 /WX`）+ ctest | 零告警，**31/31** |
| Linux | WSL `g++ -Werror -fsyntax-only linux_media/socket_linux.cpp` | `LINUX_OK`（未链接未运行，DEFERRED） |
| Go | `go vet ./...` + `go test ./... -count=1` | vet 干净；**全部包 ok**（含 e2e 4.5s、qa 26.8s） |
| 协议 | `gen.py --check` | 12 文件 up to date（`schema_rev=25`） |
| 门禁 | `runall.py` / `--selftest` | **10/10** / **44/44** |
| dup | `dupcheck.py --json` | `18313 / cap 18782 / headroom +469` |

## 26. STUN 候选链：配置 → 信令主机 → 兜底（两端同格式）

用户那台手改服务器实测只有 **8443/TCP** 通，**3478/UDP 无回包**。单目标 STUN 的表现是：
整条打洞先白等一轮探测才失败，而日志里那句话看起来像"对端不可达"——用户没法判断该去开端口、
改配置，还是这端只能走中继。这一节把"用哪个 STUN、前一个为什么被跳过"变成一行可截图的话。

### 26.1 形状（两端逐字相同）

| 情形 | 一行 |
| --- | --- |
| 首个候选就通 | `stun=119.166.153.113:3478(default)`（显式配置且不同于信令主机时是 `(config)`） |
| 换过目标 | `stun=100.27.204.28:3478(fallback#2 from=119.166.153.113:3478 reason=unreachable)` |
| 全失败 | `stun=none tried=119.166.153.113:3478,100.27.204.28:3478 detail="STUN 无回包（100.27.204.28:3478，第 2/2 次，每次 500ms）：未开端口/被防火墙拦/地址写错"` |

顺序 ①显式配置 ②信令主机:3478 ③`100.27.204.28:3478`；每项一次探测预算（客户端 500ms）、
最多 3 项、去重**发生在截断之前**（重复项占名额 = 少试一个真实候选）。
reason 词表两端一致：`unreachable`（有应答能力但这次没回）/ `bad_target`（地址本身不合法）。
全失败带的是**最后一项**的 detail，不是"都不通"。

### 26.2 改动

- Android：`net/StunTargets.kt`（`KNOWN_GOOD`/`MAX_CANDIDATES`/`candidates`/`describeFallback`）、
  `net/StunProbe.kt`（`Chain`、`probeChain`、`lastFailure`、`describe`）、
  `net/P2pChannel.kt`（`Offer.stunTargets`/`signalingHost`，单次 500ms）、
  `MainActivity.kt`（`buildUdpOffer(stun: List<PunchAddress>)` + 面板 `describeFallback`）
- native：`p2p_wiring.hpp`（`PunchWiringConfig.stun_candidates`、`BuildStunCandidates`、
  `ProbeStunChain`、`StunChainResult`、`kFallbackStunHost`、`PunchAttempt.stun_line`）、
  `p2p_wiring.cpp`（链式探测 + `EmitPathLog(log, chain.line)`）、
  `host/main.cpp`（`--stun` → 信令主机 → 兜底建链，`punch.stun_candidates`）

### 26.3 判据与红证据

| 判据 | 内容 | 怎么让它红过（实测） |
| --- | --- | --- |
| `StunChainTest.configuredWinsAndListIsDeduped` | 链顺序 配置→信令→兜底，重复项只留一次 | 去重失效 → `expected:[119.166.153.113:3478, 100.27.204.28:3478] but was:[…4 项…]` |
| `StunChainTest.signalingHostUnreachableFallsBackAndSaysWhy` | 换目标写清 `fallback#2 from=… reason=unreachable` | 不记跳过项 → 行缺 `fallback#2 from=…` |
| `StunChainTest.allUnreachableReportsTheLastDetail` | 全失败带最后一项原始 detail | 不记 `lastFailure` → 行只剩 `stun=none tried=…` |
| `StunChainTest.duplicateTargetInChainIsProbedOnce` | 同一地址只探一次 | 挡不住重复 → `expected:<2> but was:<4>` 次探测 |
| `StunChainTest.firstCandidateSucceedsWithoutFallbackNote` | 首个成功不许带 fallback 形状 | 成功也走 fallback 分支 → `NoSuchElementException: List is empty` |
| `p2p_wiring_stun_candidates_order_and_dedupe` | native 同一条链：顺序、去重、上限 3 | `SameAddress` 恒 false → 5 处断言红（链序、live.size 3≠2） |
| `p2p_wiring_stun_chain_falls_back_and_says_why` | native 行与客户端逐字同格式；第一项真的等满一轮 | 删 `(fallback#…)` 段 → 行不符 |
| `p2p_wiring_stun_chain_all_unreachable_keeps_last_detail` | native 全失败：`tried=` 顺序 + 最后一项 detail | 删 `detail=` 段 → 三条断言红 |
| `p2p_wiring_blocked_nat_reports_fallback_reason`（扩充） | STUN 决策行必须进日志，且与 `attempt.stun_line` 一致 | 删那行 `EmitPathLog` → `stun_line_logged` 红 |

**假绿记录（值得留着）**：native 链用例第一版用 `VirtualNet` 的 STUN 应答器，
随便编的"死地址"（198.51.100.7:3478）**照样收到回包** —— 应答器对任何公网目的地址都会回，
所以"这一项死、下一项活"的时序根本造不出来，用例看起来绿、其实没量到换目标。
改成脚本化 `OneTargetStunSocket`（只回指定目标，其余推进假时钟超时）才有意义。
判据纪律的同一句话：**先造一个到了自己那份证据上必须变红的输入**。

### 26.4 本轮全量验证（commit `75c868c4`）

| 项 | 结果 |
| --- | --- |
| Android `:app:testDebugUnitTest --rerun-tasks`（JDK 17） | **962 通过 / 0 失败 / 3 跳过**（957 → +5 链用例） |
| MinGW ctest | **83/83**（`nycdesk_tests` 748 条用例） |
| MSVC `/W4 /WX` + ctest | 零告警，**31/31**（含 `nycdesk_host.exe`：`host/main.cpp` 建链编过） |
| 门禁 / selftest / codegen | **10/10** / **44/44** / 12 文件 up to date（`schema_rev=25`） |
| dup | `18685 / cap 18840 / headroom 155`（input `651ceead83ee`，**黄色**：下一批先抽公共段） |
| 真机（5G、3478 不通、面板三行） | **DEFERRED** —— 不碰任何手机，包由 Captain 出、用户自己装 |

已知未覆盖：Linux 侧只做过 `g++ -fsyntax-only`；`linux_media` 与 host-build 的 ctest 没在本轮重跑
（本轮未改平台层文件）；两端链的**真实时延差**要等用户在 5G 上实测才成立 —— 本地数字只证明接线与判据。

## 27. 中继候选链 + 换网重连（2026-12-07 现场：服务端广告了自己的全局 IPv6）

现场：服务端把中继地址广告成 `[2408:8215:f1c:8980:c5a:b89a:7593:afd6]:8443`，用户在 5G 上
没有到它的路由 → 客户端只拨这一个地址，拿到 `NoRouteToHostException` 就报
`RELAY_UNAVAILABLE`。而**同一次会话的信令**刚刚经 `<信令主机>:<入口端口>` 连通过 ——
中继与信令共享入口（首字节 `N` 即中继），那条路在同一秒里是好的。

### 27.1 改动

| 位置 | 内容 |
| --- | --- |
| `net/RelayTargets.kt`（新） | 候选链（广告地址 → 信令主机:入口端口，去重、去掉未指定/链路本地字面量）；失败类型稳定词 `no_route/timeout/refused/dns/not_relay/other`；`tried=` 一行；IPv6 建连预算 3s；`isAddressMismatch` |
| `net/RelayPrelude.kt` | `dialAll()`：逐个候选拨号，连不上/不是中继才换下一个；票据类拒绝立刻失败；全失败抛 `Unavailable(tried=…)`。`dial()` 加注入点 `opener`（单测不碰真网络）；真拨号抽成 `connectTcp` |
| `net/RelayEndpoint.kt` | `Unavailable` 带 `tried: List<Attempt>`，message 变成 `…：tried=[v6]:8443(no_route),aisvr.asia:8443(timeout)` |
| `net/SessionClient.kt` | `relayTargets` 参数；换目标逐个回调并记 `relayTriedLine`（面板/日志同一行） |
| `net/SessionChannel.kt` | `relayTargets` 贯穿 `open`/`openPlanned`/`connectPinned` |
| `net/ReconnectPath.kt`（新） | 重连三态与原因：`重连：打洞` / `重连：中继 reason=…` / `重连：直连`；首次连接返回空串（那一行不变） |
| `MainActivity.kt` | 建链时用 `RelayTargets.chain(grant, signalingHost, signalingPort)`；`realConnectAttempts` 计数；重连时写面板三态行 |

重连时打洞**一律重新探测**：`P2pChannel.attempt` 每次拿新 socket → 新 NAT 映射。
复用上一场的 srflx 等于对一个已经不存在的洞打三秒。

### 27.2 判据与红证据

| 判据 | 内容 | 怎么让它红过（实测） |
| --- | --- | --- |
| `RelayChainTest.候选链：广告地址在前、信令入口在后…` | 链序、去重、`fe80::`/`::` 不入链 | 删掉 `add(signalingHost, entryPort)` → 5 条用例红（含端到端那条） |
| `RelayChainTest.广告地址无路由（IPv6）→ 改用信令入口成功…` | 换目标成功且记下被跳过的地址与 `no_route` | 只留广告地址 → 拿到 `Unavailable`，用例红 |
| `RelayChainTest.两个候选都不通 → RELAY_UNAVAILABLE 逐条列出…` | reason 同时含 `[2408:…]:8443(no_route)` 与 `aisvr.asia:8443(timeout)` | 无路由归成 `other` → 3 条红；message 退回"连不上 …" → 两条断言红 |
| `RelayChainTest.ERR replay 不换地址重投` | 票据死掉后第二个中继 `accepted == 0` | `isAddressMismatch` 恒 true → 第二个中继被拨，用例红 |
| `RelayChainTest.失败类型是稳定词，IPv6 预算压到 3 秒` | classify 五类 + `connectBudgetMs` 3000/10000 | 同上（归 other）→ 红 |
| `SessionPathFallbackTest.中继广告地址不通 → 改用信令入口建立会话…`（新增） | 真 TLS 端到端：`route=RELAY`、`TLSv1.3`、`relayTriedLine` 含 `127.0.0.1:<closed>(refused)`、信令入口被拨一次 | 删候选② → 用例红 |
| `ReconnectReprobeTest.重连在新 socket 上重新探测 STUN…` | 第二次 attempt 的**新** io 上必须出现 STUN 请求 | 给 `attempt` 加"缓存上一场探测" → 用例红 |
| `ReconnectReprobeTest.三态/重连行/取原因` | `重连：打洞|中继|直连` + `reason=` 取稳定词；首次为空串 | `line()` 恒返回空 → 用例红 |

### 27.3 两条现场口径

1. **票据类拒绝不换地址**：`replay/superseded/bad_token/role_taken/pair_timeout` 说明票据已在
   真中继上被消费或作废，换地址重投同一张票只会再被拒一次，还可能触发 replay 防护。
   只有 `bad_prelude` / `eof_before_paired`（一个字节的会话都没建立）才算"这个地址不是中继"。
2. **IPv6 要快速失败**：没有路由是 `ENETUNREACH`（秒回），黑洞才会等满预算；
   所以 v6 候选的 connect 预算压到 3s，剩下的时间留给**已验证**的信令入口。

### 27.4 本轮验证（commit `3208370b`）

| 项 | 结果 |
| --- | --- |
| Android `:app:testDebugUnitTest --rerun-tasks`（JDK 17） | **973 通过 / 0 失败 / 3 跳过**（962 → +11：RelayChain 6 + Reconnect 4 + 端到端 1） |
| 门禁 / selftest / codegen | **10/10** / **44/44** / 12 文件 up to date（`schema_rev=25`） |
| dup | `18695 / cap 18899 / headroom 204`（input `37a4518ea9af`）—— 抽出 `P2pTestSupport.answerStun` 之前是 99（黄色），抽完回到通过 |
| native | 本轮**未改**，未重跑 MinGW/MSVC（上一轮 `75c868c4`：83/83、零告警 + 31/31） |
| 真机（5G、广告 v6、面板三行） | **DEFERRED** —— 不碰任何手机 |
