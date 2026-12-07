# NYCD-164 P2P 打洞 `InvalidArgument` 根因

- 分支：`feat/NYCD-164-p2p-rootfix` @ **`492036d8`**，起点 main `8da2e206`
- 范围：只动 `native/`（+ `docs/relay.md`、`reports/`）。没有碰 `apps/`、`server/`、`STATUS.md`。
- 真机：**没碰任何手机**（按 CREW 2026-12-04 口径）。

---

## 0. 结论（先看这一段）

1. 现场那 22 对 `session_link=udp_skipped reason=InvalidArgument` +
   `relay_grant_skipped reason=InvalidArgument` **不是打洞失败**。它们是信令链路重连期间，
   `signaling::Client::WaitPunchOffer` / `WaitRelayGrant` 把「链路不在」这个**暂时状态**
   写成了 `InvalidArgument`（"调用方参数非法"）。两条回调共用同一个 `Client`，所以同拍、同理由。
2. 那几场真会话**一次都没有尝试打洞**：整份日志里 `p2p_path=` / `p2p=punched` 一条都没有，
   中继票在会话建立前 1.3 秒就到了（不够跑完 3 秒打洞预算）。宿主这一侧只能证明"没有人提交
   `punch_offer`"，**为什么没提交在客户端日志里**（安卓归 NYCD-163；本机 DEFERRED 三步验法见 §6）。
3. 顺着任务书列的 socket 可疑点，另找到两个"打洞永远走不通"的真缺陷，都已修：
   - `RunPunchExchange` 把本端地址硬写成 `0.0.0.0` 报给对端 → 同网段/同 NAT 最该走的
     local 候选不可用，只能靠 NAT hairpin 的 observed 地址；
   - `OpenUdpSocket` 不初始化网络层：当 UDP 是进程里**第一条**网络调用时，
     `getaddrinfo` 在 WSAStartup 之前失败 → 直接返回 `InvalidArgument`（桌面主控端一旦接上
     打洞，第一步就会撞到；本机已用独立进程确定性复现）。

---

## 1. 根因

### 1.1 `InvalidArgument` 的真来源（`signaling_client.cpp:257` / `:298`）

```cpp
Status Client::WaitRelayGrant(protocol::SignalingRelay* grant, std::uint32_t timeout_ms) {
  std::unique_lock<std::mutex> lock(mu_);
  if (socket_ == nullptr || !pump_active_) {
    return Status::InvalidArgument;   // main 的原文；链路重连中 Drop() 之后就是这一支
  }
  ...
```

`LinkSupervisor` 每次重连前调 `Link::Drop()` → `Client::Close()`，把
`socket_` 置空、`pump_active_ = false`；`Wait*` 于是返回 `InvalidArgument`，宿主
`AcquireSessionSocket` 每 200ms 把两条都当"非 Timeout/NotFound 的失败"打成告警。

**时序对得上**（真机日志）：

- `09:57:08.151 signaling_state state=reconnecting attempt=1` → 200ms 内开始成对出现；
- `09:57:22.810 signaling_state state=online attempt=0` → 最后一对在 `22.552`，之后归零；
- 22 对 = 两个重连窗口里的空轮询，节奏就是 `kDirectPollMs = 200`（`host_runner.cpp:199`）。

**为什么不可能来自 socket 层**：`RunPunchExchange` 只在**拿到 offer 之后**才开 UDP socket
（`p2p_wiring.cpp:201`），而整份日志零行 `p2p_path=udp_failed stage=socket|stun|exchange`。
如果是 socket 层返回 `InvalidArgument`，那一行一定会先出现。

**为什么不是宿主壳自己的判空**：两个 lambda 里的 `signaling == nullptr` 分支只在启动时
`--via-signaling` 未配置时成立；`signaling` 一生只赋值一次（`native/host/main.cpp:1559`），
重连不会把它重置。

### 1.2 为什么真会话一次都没打洞（对任务前提的修正）

任务书给的推断是"这两条成对错误 = P2P 那条路坏了"。实测要说清两件事：

- 22 对错误是**信令重连窗口**的噪音，与打洞是否可用无关；
- 但"真会话从来没走 UDP"是真的。证据：整份 `host-20261207-095030.log` 里
  `p2p_path=`、`p2p=punched`、`punch_offer` 全部 0 行；`relay_grant` 在 `09:50:38.0` 到达，
  `session_link=relay` 在 `09:50:39.5` 打出——中间只有 1.5 秒，而一次打洞预算是 3 秒。
  所以客户端**在 STUN/配置阶段就停了**，没有提交端点。

宿主侧只能证明"没有 offer 到"。客户端（安卓）的 `path=udp_fallback stage=stun|config` 才是
下一步证据；本线程不碰安卓，写在 §6 的三步验法里。

### 1.3 两个会让打洞永远失败的缺陷

**(a) 本端 local 候选是 `0.0.0.0`**（`p2p_wiring.cpp:251`）

`RunPunchExchange` 以前写死 `local.host = "0.0.0.0"`，对端拿到这个目标后无法用；
同一 Wi-Fi（手机↔PC）本应走 local 候选，实际只能依赖 observed（NAT hairpin）。
夹具还把这个值当成期望值钉住了（`p2p_wiring_test.cpp:281` 旧断言
`strcmp(peer.local.host, "0.0.0.0") == 0`）——**夹具与实现错在同一个假设上**，和 NYCD-18 同一形状。

修法：`PunchWiringConfig::self_local_host`（壳用 `config.lan_ipv4.front()` 填，与 `lan_addr=`
同源）；不知道就留空，不再编一个 `0.0.0.0`。真会话用例走 `127.0.0.1` 的 local 候选打通，
证明这条路径本身可用。

**(b) `OpenUdpSocket` 可能是进程第一条网络调用**（`udp_socket.cpp:178`）

`ResolveUdpAddress` 走 `getaddrinfo`；Winsock 在 `WSAStartup` 之前对它一律失败，
`OpenUdpSocket` 原样把 `Status::InvalidArgument` 返回，调用方看到的是
`本端开不出 UDP socket（端口被占或平台不支持）`。宿主侧因为 `RunHost` 先开了 TCP 监听，
顺序被掩盖；**桌面主控端的打洞回调在 `DialSession` 之前**，一旦接线就是第一条网络调用。
本机复现：一个只调 `OpenUdpSocket` 的独立进程，修前 `status=InvalidArgument`、修后 `status=Ok`。

修法：`OpenUdpSocket` 入口先 `PlatformNet().init()`（幂等；与 `net_socket.cpp` 的 TCP 入口
同一纪律）。

---

## 2. 改了什么（file:line）

| 文件 | 改动 |
| --- | --- |
| `native/common/src/signaling/signaling_client.cpp:228,258,299` | 链路未就绪从 `InvalidArgument` 改成 `Busy`（"稍后重试"，不是调用方错）；`RequestRelay` 同一处 |
| `native/common/src/session/host_runner.cpp:241,274` | `udp_punch`/`relay_grant` 把 `Busy` 当正常空轮询，不再每 200ms 打一行 |
| `native/common/src/session/host_runner.cpp:1110` | `session_link=` 改成统一格式：`link=udp|relay|direct local=… remote=… rtt_ms=…`（直达/中继的未知字段写 `unknown`/`0`） |
| `native/common/include/nycdesk/session/link_info.hpp`（新） | `LinkKind` / `LinkFacts` / `FormatSessionLink` 的唯一一份；宿主与主控端共用 |
| `native/common/include/nycdesk/session/{host_runner,client_runner}.hpp` | 打洞回调增加 `LinkFacts*` 出参（地址/RTT 从打洞现场带出来） |
| `native/common/src/session/client_runner.cpp:1486,1536` | 主控端打同样的 `session_link=`；`Busy` 不再写成 `path=udp_fallback` |
| `native/common/src/session/p2p_wiring.cpp:28,251` | `PunchLinkFacts()`（地址/RTT 唯一口径）；本端不再报 `0.0.0.0` |
| `native/common/include/nycdesk/session/p2p_wiring.hpp` | `PunchWiringConfig::self_local_host` |
| `native/host/main.cpp:1856,1887` | 壳把 `lan_ipv4.front()` 填进 self 候选；`p2p=punched` 增 `rtt_ms=`；facts 走 `PunchLinkFacts` |
| `native/common/src/transport/udp_socket.cpp:178` | `OpenUdpSocket` 先初始化网络层 |
| `tests/native/p2p_host_link_test.cpp`（新，4 条） | 信令离线语义 / 真 RunHost 离线不刷错 / 真回环 UDP 全会话 / 主控端同格式 |
| `tests/native/udp_first_call_test.cpp`（新） | 独立进程：UDP 作为第一条网络调用必须能开 |
| `tests/support/punch_rendezvous.hpp`（新） | 从 `p2p_wiring_test` 抽出的信令替身（两条用例共用，不复制） |
| `tests/support/decoder_stub.cpp` | 补编码器出口替身（链接 `RunHost` 需要） |
| `native/CMakeLists.txt` | 新用例、新探针、`signaling_client.cpp` 进测试二进制（与 `relay.cpp` 同一先例） |
| `docs/relay.md:152` | `session_link=direct / relay / udp` + 三个地址字段 |

---

## 3. 红 → 绿原文

### 3.1 复现 `InvalidArgument`（把 3 处 `Busy` 改回 main 的 `InvalidArgument` 后重编）

```
[ RUN      ] p2p_host_link_signaling_offline_is_busy
    offline_wait relay=InvalidArgument punch=InvalidArgument
  FAIL ...:122 CHECK 失败: relay == Status::Busy
  FAIL ...:123 CHECK 失败: punch == Status::Busy
[ RUN      ] p2p_host_link_offline_poll_is_silent
    offline_poll ran=1 punch_polls=4 relay_polls=4 len=455
    [red] session_link=udp_skipped reason=InvalidArgument
    [red] relay_grant_skipped reason=InvalidArgument
  FAIL ...:180 CHECK 失败: !HasLine(log, "InvalidArgument")
  FAIL ...:181 CHECK 失败: !HasLine(log, "udp_skipped")
  FAIL ...:182 CHECK 失败: !HasLine(log, "relay_grant_skipped")
```

修好后：

```
    offline_wait relay=Busy punch=Busy
    offline_poll ran=1 punch_polls=4 relay_polls=4 len=...
[       OK ] p2p_host_link_signaling_offline_is_busy
[       OK ] p2p_host_link_offline_poll_is_silent
```

### 3.2 复现"会话日志没有地址字段"（把 `session_link=` 改回只打 link 后重编）

```
    session_link=[session_link=udp]
  FAIL ...:241 CHECK 失败: link.rfind("session_link=udp ", 0) == 0
  FAIL ...:242 CHECK 失败: HasLine(link, "local=127.0.0.1:")
  FAIL ...:243 CHECK 失败: HasLine(link, "remote=127.0.0.1:")
  FAIL ...:244 CHECK 失败: HasLine(link, "rtt_ms=")
```

修好后（真 RunHost + 真回环 UDP + 假信令 + 完整 SRP 握手）：

```
    udp_client outcome=0 reason=打洞成功 peer=127.0.0.1:60961 rounds=1 probe_tx=1 probe_rx=1 ack_rx=1
    session_link=[session_link=udp local=127.0.0.1:60961 remote=127.0.0.1:60960 rtt_ms=30]
[       OK ] p2p_host_link_udp_session_end_to_end
```

### 3.3 复现 socket 层 `InvalidArgument`（`OpenUdpSocket` 撤掉初始化后重编）

```
$ ./udp_first_call_test.exe
udp_first_call status=InvalidArgument port=0
exit=1
```

修好后：

```
udp_first_call status=Ok port=58284
exit=0
```

### 3.4 本端 local 候选（只把 `p2p_wiring.cpp` 的 self_local_host 改回 `0.0.0.0`）

```
    udp_client outcome=1 reason=UDP 打洞不可用：本端开不出 UDP socket（端口被占或平台不支持）
    session_link=[session_link=udp_skipped reason=没有收到对端的打洞请求…]
  FAIL ...:240 CHECK 失败: client_attempt.outcome == PunchOutcome::kPunched
  FAIL ...:246 CHECK 失败: link.rfind("session_link=udp ", 0) == 0
```

（这一条还顺带暴露了 3.3：回退后客户端线程先于宿主网络初始化时直接开不出 socket。）

---

## 4. 为什么 158 的测试是绿的，真机却从没走通

1. **判据对象不对**：`p2p_wiring_test` 注入的是假 `PunchExchange` + 用户态 NAT 替身，
   量的是"打洞出来那条流的 RTT ≤ 预算"。一个会话**回落到中继**同样能让这组断言全绿——
   它从来没有断言"这次会话最终选的是 UDP"。
2. **没有一条用例跑产品壳**：`WaitPunchOffer(1ms)` / `WaitRelayGrant(1ms)` 只在
   `native/host/main.cpp` 的回调里被调用；测试里换成假 exchange，于是
   `InvalidArgument` 那一支永远走不到。
3. **夹具与实现同错**：旧断言把 `0.0.0.0` 当成"本端地址"的期望值（`p2p_wiring_test.cpp:281`），
   于是"报一个对端不可用的 local 候选"被测试钉成了正确行为（NYCD-18 的形状）。
4. **端到端是 DEFERRED**：NYCD-158 报告 §7 明写"Android 那一步没开工"；桌面壳也没接打洞
   （§8 第 4 条）。所以"宿主↔真主控端走 UDP"这一段从来没有任何用例或真机验收。
5. **日志口径本身不成立**：`session_link=udp_punched` 只有 link，没有地址/RTT，也没进
   `session.start` 事件；复核时无法与直连/中继区分证据链（这次把它改成三端同一组键）。

---

## 5. 验证数字（最终 head）

（本节数字在最终 head `492036d8` 上实测。）

| 项 | 结果 |
| --- | --- |
| MinGW ctest | **85/85**（两连；见 §5.1 的 flake 口径） |
| MSVC `/W4 /WX` 全量构建 | **0 告警**（`tools/build/build_win_media.sh`，`nycdesk_host.exe`/`nycdesk_client.exe` 产物齐全） |
| MSVC ctest | **31/31**（`-j 1 -E local_input`） |
| 新用例 | `p2p_host_link` 4/4；`udp_first_call` PASS |
| 门禁 `python tools/ci/runall.py` | **10/10**，dup `19370 cap 19567 headroom +197`（黄色，见 §5.2） |
| 门禁自检 `--selftest` | **44/44** |
| 协议生成物 | `python protocol/codegen/gen.py --check`（schema_rev=25，未改 schema） |
| `native/host/main.cpp` 编译 | MinGW `-fsyntax-only` 通过 + MSVC `/W4 /WX` 全量通过 |
| 真机 | **DEFERRED**（§6） |

### 5.1 MinGW ctest 口径

**最终 head：`85/85` 通过**（`-j 1 -E local_input`，115.9s；+`p2p_host_link`、+`udp_first_call`）。

一条如实口径：`host_audio_stop_keeps_video_flowing` 在本机是**既有 flake**，与本次改动无关：

- 基线（未改代码）两次：`83/83`、`82/83`（就是它红）；
- 改后第一次全量：`83/84`（还是它红，`audio_after <= 1` 拿到 2）；
- 单独复跑三连：`0 包`（过）/ `0 包`（过）/ `2 包`（红）；
- 最终全量：`85/85`。

它是"关音频后还有 1~2 个包在路上"的负载相关边界抖动。没有放宽断言，只记录。

### 5.2 dup（未抬阈值，未改 cap 公式）

```
PASS dup [yellow] ratio=0.014849 tokens=19370/1304473 cap=19567(ratio) headroom=197
     ratchet[stale]（基线 digest 824b721447ec → 本次 f45e93aead32；本轮不报警）
```

`headroom 197 < 200` = 黄区。`dupcheck --json` 的 `matches` 里**没有**本次新增文件：
吃量的是新代码本身进了窗口，不是复制。下一批开工前按 CREW 先抽存量重复
（`FileSenderTest.kt × FileTransferControllerTest.kt` 91 token、`socket_win × socket_linux`
84 token 是当前最大的两块，都不在本线程范围）。**没有 `--update-baseline`**：那会动
`tools/ci/dup_baseline.json` 与 `rules.lock.json` 的签名，属合并时的动作。

---

## 6. 未验证 / DEFERRED

### 6.1 真机三步验法（交给用户；本线程不碰手机）

1. **装新包**：用本分支的宿主 + 含打洞接线的安卓 APK（APK 是 NYCD-163 的产物；
   装之前先确认手机上那份确实包含 `P2pChannel`，否则验的是旧客户端）。
2. **连一次**：手机 5G（或热点）→ 配对码连接，跑 30 秒。
3. **读两侧日志**：
   - 宿主：`grep -E "session_link=(udp|relay|direct) " host-*.log`。
     期望 `session_link=udp local=<PC 的 LAN/映射>:<port> remote=<手机出口>:<port> rtt_ms=<n>`，
     并且有 `p2p=punched role=host`、`p2p_path=udp_punched`。
   - 手机 logcat：`path=udp_punched rtt=…`。
   - 如果宿主是 `session_link=relay`、手机是 `path=udp_fallback stage=stun reason=stun_unreachable`
     → 5G 侧 UDP 3478 不通（安全组/运营商）；在 endpoint 配置里换 `stun`，或放开 3478/udp。
   - 如果 `stage=punch reason=punch_timeout|punch_symmetric` → NAT 判定结果，按原因走中继。

**确认这次真的走 UDP，grep 这一个字段**：宿主日志里的
`session_link=udp local=`（`udp` 后面必须跟空格和 `local=`，旧版本这里只会是
`session_link=relay`/`direct`，或者根本没有 `local=`）。

### 6.2 没做

- **MSVC ctest 的 `local_input`**：按设计排除（本任务绝对禁止测试向真实桌面注入输入）。
- **安卓侧 `session_link=` 字段**：不在本线程范围（`apps/android` 归 NYCD-163）。
  安卓目前打的是 `path=udp_punched …`，键名与宿主不同；建议 NYCD-163 补同样三字段。
- **真机 STUN/打洞**：DEFERRED（§6.1）。
- **`host_audio` flake**：记录未修（§5.1）。

---

## 7. 与其它线程的边界

- `apps/desktop_ui` / `docs/ui-ia.md` / `STATUS.md`：未动（NYCD-161）。
- `apps/android`：未动（NYCD-163）；上面的字段建议以交接形式给出。
- `server/signaling`：未动（NYCD-162）。服务端 `punch_offer` 转推逻辑本次核对过：
  `SubmitPunch` 按会话内其他连接转发，宿主只要在线就在目标集里。
- `tools/ci/*`：未改阈值、未改 `rules.toml`、未刷 baseline。
