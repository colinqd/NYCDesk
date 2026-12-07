# NYCD-170 宿主打洞与中继并发

分支 `feat/NYCD-170-punch-relay-concurrent`，从 main `3cc4c663` 起。未 push、未开 PR。

## 结论

被控端不再把打洞跑在"等会话"的那条线程上：打洞有自己的线程，等待线程继续取中继票、拨中继、
建会话（TLS 仍只在等待线程上跑一次）。实测两条腿同时推进时中继 **209–409 ms** 拿到票并建出
会话，而打洞那条腿在同一个窗口里被干净收掉（`punch=abandoned`，线程 join、socket 关）。
跨链路候选因此可以重新提交 `punch_offer`（Android 竞速层已改回同时提交），中继一秒都不等它。

## 根因

### 为什么以前是串行

`native/common/src/session/host_runner.cpp` 的 `AcquireSessionSocket`（原文 236–267 行）是**一个**
循环：`Accept()` → `udp_punch()` → `relay_grant()`。打洞被当成"一次会阻塞的轮询"调在这个循环里，
而它的阻塞不是一处 sleep：

1. `ProbeStunChain` 沿候选逐个探测，每个候选 `stun_timeout_ms` = 800 ms（宿主侧 3 个候选上限）；
2. `SubmitSelf` / `WaitPeerOffer` 是信令往返；
3. `RunPunch` 再叠 3 s（`PunchConfig::timeout_ms`）的探测循环。

三段时间全落在**同一条线程**上。于是只要对端提交过 `punch_offer`，中继票在那段时间里
**一次都不会被取**——没有任何互斥量参与，唯一的原因是这条线程正忙着。这不是"逻辑上要先打洞"，
而是"只有一个人干活"。

### 为什么以前的修法是绕开而不是解开

NYCD-167 的取舍：跨链路候选**不提交** `punch_offer`。这是对的**权衡**、不是解：它把"3 秒内出画面"
换成了"蜂窝网下永远看不到 `path=udp`"。批量调预算（例如把 3 s 改成 1 s）也不是解——预算长度由
"两端的探测必须落在同一时间窗里"决定，砍它等于拿打洞成功率换延迟。

### 这次怎么解开的

把两件事分开：**取流**（可能阻塞一整个预算）与**仲裁**（谁先成）。

- 打洞挪进 `PunchLeg`（`host_runner.cpp:262`）：一条线程只调 `HostConfig::udp_punch`，结论通过
  `Take()` 交回，`Stop()` 取消 + join；
- 等待线程仍按原顺序做 直连 accept（200 ms 一拍）→ 中继取票 → 拨中继 → **会话 TLS**；
- 会话 TLS 仍只在等待线程上跑，一次会话仍然只有一次握手。并发的只是"拿到一条原始流"，
  "建会话"不并发 —— 这样既不会出现两条半开会话互相挡住对端 accept 循环（NYCD-167 的现场教训），
  也不需要给 TLS 加锁。

### 为什么"取消"是实现的一部分而不是优化

输掉那条腿的线程**必须 join**（它捕获了壳里的信令对象，不能带着它活过这次调用）。如果没有取消，
中继已经接上还要再等满 3 s 才能开画面——那正是这条线程要解决的问题本身。所以
`HostConfig::UdpPunchSource` 的签名里加了中止信号（`host_runner.hpp:104`），一路传到真正在等的地方：

| 层 | 检查点 | 粒度 |
| --- | --- | --- |
| `transport::RunPunch` | 每一步之前（`udp_punch.cpp:348`） | 20 ms（一次 Step 的收包切片） |
| `transport::QueryStun` | 收包循环每次空轮询（`udp_punch.cpp:269`） | 20 ms |
| `ProbeReflexiveAddress` / `ProbeStunChain` | 两次探测之间（`udp_punch.cpp:391`、`p2p_wiring.cpp:103`） | 一个候选（≤800 ms） |
| `RunPunchExchange` | 开 socket 前、SubmitSelf 前（`p2p_wiring.cpp:241/282/343`） | 一次信令往返 |
| `session::OpenUdpPath` | `RunPunch` 返回后（`p2p_path.cpp:34`） | — |

取消**不算失败**：日志是 `p2p_path=udp_cancelled reason=race_lost`，不是 `udp_failed` ——
把主动放手写成"网络故障"会让每一条走中继的会话都留下一条假故障记录。

### 将来加第四条腿时怎么不再犯

判据只有一条，写在 `PunchLeg` 的类注释里：

> **凡"可能阻塞一个预算"的取流动作，都不许出现在等待线程上。** 会阻塞就给它自己的线程 +
> 一个 cancel + 一个 `Take()` 出口；反过来，凡是"建会话"（TLS / SRP / 通道）的动作都留在等待线程上，
> 一条会话同一时刻只允许一次。

`PunchLegReporter`（`host_runner.cpp:395`）把这个契约焊在函数出口上：五条 `return` 里漏一条就会
留下一个线程，所以"取消 + join + 写结局"是 RAII，不是散落的调用。

## 改动清单

| 文件 | 改了什么 |
| --- | --- |
| `native/common/src/session/host_runner.cpp` | 新增 `PunchLeg`（262）、`PunchLegReporter`（395）、`PollPunchLeg`（411）、`LegFacts`（215）；`AcquireSessionSocket`（441）重写成"等待线程只做直连/中继/仲裁"；拨中继前**最后一眼**看打洞腿（518–523，"先成的先用"）；`session_race` 一行（1367）；`link_armed` 加 `punch=`（620） |
| `native/common/include/nycdesk/session/host_runner.hpp` | `UdpPunchSource` 加 cancel 形参 + 契约说明（99–107） |
| `native/common/src/session/p2p_wiring.cpp` | `cancelled()/abandon()`（232–243）+ 四个检查点；`ProbeStunChain` 传 cancel；`UdpPathRequest::cancel`（387）；`result.cancelled` 分支（393） |
| `native/common/include/nycdesk/session/p2p_wiring.hpp` | `PunchWiringConfig::cancel`、`ProbeStunChain(..., cancel)` |
| `native/common/src/session/p2p_path.cpp` | 取消优先于"打洞成功"（34–40）：中继已接上就不再交换会抖一次 |
| `native/common/include/nycdesk/session/p2p_path.hpp` | `UdpPathRequest::cancel`、`UdpPathResult::cancelled` |
| `native/common/src/transport/udp_punch.cpp` | `RunPunch` / `ProbeReflexiveAddress` / `QueryStun` 的取消检查 |
| `native/common/src/signaling/punch_source.cpp` + `punch_source.hpp`、`client_runner.*`、`native/host/main.cpp` | 签名跟齐；宿主壳把 cancel 交给 `PunchWiringConfig`；主控端调用点传 `nullptr` |
| `apps/android/.../net/SessionChannel.kt` | `relayFirst`（186）：中继与打洞**同时**开拨、中继不让位、`punch=submitted` 只在真开拨时打、两条腿各用一个 `SessionClient`（否则 `viaRelay` 会污染赢家的路线判定）、`isFatal = { false }`（两条腿都只是拨号，身份错误在 `finish` 里） |
| `tests/native/host_punch_relay_race_test.cpp` | 新用例 4 条（见下） |
| `tests/support/host_session_harness.hpp` | `WaitingHostConfig`、`RunHostForMs`、`RunHostWhile`（抽公共段，不为凑绿） |
| `tests/support/host_log_line.hpp` | `WaitForLogLine`（原在 `p2p_host_link_test.cpp` 里，抽出来） |
| `apps/android/.../SessionPathFallbackTest.kt` | 跨链路那条用例的判据从"提交 0 次"改成"提交 ≥1 且中继仍 <1.5 s、`winner=relay`" |

### 语义上没动的三件事（都有用例继续钉着）

1. 打洞成功 → `link=udp`（`host_punch_relay_race_punch_wins_never_dials_relay`、`p2p_host_link_udp_session_end_to_end`）；
2. 打洞失败 → 中继接管，且失败原因仍是 `p2p_path=udp_failed` / `session_link=udp_skipped`（`host_punch_relay_race_both_fail_keeps_classification`）；
3. 直连仍优先（`host_punch_relay_race_direct_still_wins`）。

## 验证

### 红→绿（原生，先红后绿）

**怎么弄红的**：把 `PunchLeg` 换回内联调用——`punch.Start()` 改成不启线程，第一处
`PollPunchLeg(...)` 换成旧的"直接 `config.udp_punch(nullptr, …)` 再取票"（脚本
`toggle_serial.py`，只用于取证，未提交）。

红（用例 1，打洞预算内中继 ≤1 s）：

```
[ RUN      ] host_punch_relay_race_relay_wins_inside_punch_budget
host: 中继接入失败（Timeout reason=pair_timeout），继续等直连会话
    punch_in_budget=1 cut=0 cut_ms=0
    race=[]
  FAIL host_punch_relay_race_test.cpp:241 CHECK 失败: Mentions(race, "winner=relay")
  FAIL host_punch_relay_race_test.cpp:242 CHECK 失败: Mentions(race, "relay=ok")
  FAIL host_punch_relay_race_test.cpp:243 CHECK 失败: Mentions(log, "session_link=relay ")
  FAIL host_punch_relay_race_test.cpp:245 CHECK 失败: grant_ms < 1000
  FAIL host_punch_relay_race_test.cpp:246 CHECK 失败: elapsed_ms < 1000
  FAIL host_punch_relay_race_test.cpp:248 CHECK 失败: punch.cut.load()
[  FAILED  ] host_punch_relay_race_relay_wins_inside_punch_budget（6 处断言失败）
```

注意 `reason=pair_timeout`：旧形态下连**拨中继的 2 s 预算**都被打洞那 3 s 吃掉了 ——
不是"晚了一点点"，是中继这一段根本没跑成。

红（用例 4，直连优先）：

```
    in_budget=1 race=[]
  FAIL host_punch_relay_race_test.cpp:383 CHECK 失败: Mentions(race, "winner=direct")
  FAIL host_punch_relay_race_test.cpp:384 CHECK 失败: Mentions(log, "session_link=direct ")
  FAIL host_punch_relay_race_test.cpp:386 CHECK 失败: nycdesk::test::Field(race, "elapsed_ms", 99999) < 1000
[  FAILED  ] host_punch_relay_race_direct_still_wins（3 处断言失败）
```

绿（恢复 `PunchLeg` 后，连跑 3 轮稳定）：

```
    race=[session_race winner=relay punch=abandoned punch_ms=439 relay=ok grant_ms=407 dial_ms=15 elapsed_ms=439]
    relay_accepted=0 race=[session_race winner=udp punch=ok punch_ms=221 relay=granted grant_ms=267 dial_ms=0 elapsed_ms=268]
    in_budget=1 race=[session_race winner=direct punch=abandoned punch_ms=247 relay=off grant_ms=0 dial_ms=0 elapsed_ms=247]
用例 4 个，失败 0 个，断言失败 0 处
```

三条线各自说明一件事：

- `winner=relay punch=abandoned punch_ms=439 grant_ms=407`：打洞跑了 439 ms 时被收掉，中继在 407 ms
  拿到票 —— **并发**。
- `winner=udp punch=ok relay=granted grant_ms=267` + `relay_accepted=0`：票已经到手，但打洞先成，
  中继一个连接都没拨（"先成的先用"+ 不泄漏）。
- `winner=direct punch=abandoned elapsed_ms=247`：直连来了就被接住，没有等在跑的打洞后面。

**Android 红→绿**（把 `relayFirst` 的 Punch 腿删掉，即回到 167 的 `punch=skipped`）：

```
SessionPathFallbackTest > 跨链路候选 → 中继立刻开拨，打洞同时提交且中继不等它 FAILED
    java.lang.AssertionError: 跨链路必须仍然提交 punch_offer：提交计数 0 说明打洞被关掉了
        at SessionPathFallbackTest.kt:207
```

恢复后该用例 5/5 通过（`tests="5" skipped="0" failures="0"`）。

### 数字

| 项 | 结果 |
| --- | --- |
| MinGW `cmake --build D:/CapyData/build/nycd170/mingw -j 4` | 零告警（`NYCDESK_WERROR=ON`） |
| MinGW `ctest -E local_input` | **86/86 通过**（基线 85 + 新套件 `host_punch_relay_race`），122.79 s |
| MSVC `/W4 /WX` 全量（`tools/build/build_win_media.sh`） | **0 告警**，`nycdesk_host.exe` / `nycdesk_client.exe` / `nycdesk_ffi.dll` 产出 |
| 门禁 `python tools/ci/runall.py` | **10/10 PASS** |
| dup | 19798 / cap 20411 / **headroom +613**，`input_digest=c3b0…`／最终值见下，比例 1.45% |
| `runall.py --selftest` | **44/44 DETECTED -> OK** |
| Android `:app:testDebugUnitTest --rerun-tasks` | **1037 / 0 失败 / 3 跳过**（与 167 基线同数：改的是既有用例的判据，没有新增用例） |
| `python protocol/codegen/gen.py --check` | 未改协议，schema_rev 仍 25 |

dup 的来路：新增约 10.6k token 让上限涨了 150，同时**净增 110 个重复 token**（`+10.6k` 里 1%，
低于全仓 1.45% 的平均值）。过程中先把余量从 573 压到 52，随后按 CREW 的规矩抽公共段
（`WaitingHostConfig` / `RunHostForMs` / `RunHostWhile` / `WaitForLogLine`）并改掉与
`candidate_race.cpp` / `client_runner.hpp` 同形的两段，余量回到 613，**没有抬阈值、没有改 cap 公式**。

## 两端日志对照（同一件事两个角度）

宿主（被控端，`host.log`）：

```
link_armed direct=1 relay=1 punch=1
relay_grant role=host session=sess-170 addr=127.0.0.1 port=…        ← 壳：票到手
relay_prelude=pairing_done role=host session=sess-170 peer=…:…
session_race winner=relay punch=abandoned punch_ms=439 relay=ok grant_ms=407 dial_ms=15 elapsed_ms=439
session_link=relay local=… remote=127.0.0.1:…
```

手机（主控端，`adb logcat -s nycdesk`，DEFERRED 三步里的期望）：

```
punch=submitted candidate=192.168.110.228:7812 relay=…:…
path=raced winner=relay elapsed_ms=… leg=relay at=…ms event=ready leg=punch at=…ms event=started
path connected 已连上：中继 …
```

判据：宿主 `session_race` 里 `winner=` 与手机 `path=raced winner=` 必须一致；宿主的
`punch=abandoned`（打洞还在跑）配 `grant_ms < 1000` 就是"并发真的发生了"。

## DEFERRED：真机 5G 三步（本线程未碰任何手机、未出包）

1. 用本分支构建宿主（`D:/CapyData/build/nycd170/win_media/nycdesk_host.exe`，sha 见报告末）
   与 APK（`apps/android` 当前树），手机走 5G、被控端在家里局域网，点一次连接等首帧。
2. 手机 `adb logcat -s nycdesk | grep -E "punch=|path=raced"`：
   - 期望 `punch=submitted candidate=<局域网候选> relay=<中继>`；
   - 期望 `path=raced winner=relay elapsed_ms=<1500 以内>`；
   - 若打洞侥幸先成：`path=raced winner=punch`，此时宿主应是 `session_link=udp`。
3. 宿主日志 `grep -E "session_race|session_link=|p2p_path=" host.log`：
   - 期望一行 `session_race winner=relay punch=abandoned punch_ms=<几千以内> relay=ok grant_ms=<1000 以内>`；
   - 期望 `p2p_path=udp_cancelled reason=race_lost`（打洞被收掉），**不是** `udp_failed`；
   - 期望 `session_link=relay`。若同时看到 `p2p_path=udp_punched` 与 `session_link=udp`，
     说明这次打洞先成（同样合法）。

## 没做到 / 已知边界

- **信令 RPC 期间的中继轮询**：`signaling::Client` 用一把 `mu_` 覆盖所有 RPC，打洞线程在
  `SubmitSelf` 期间持锁最长一个 RPC 超时，此时等待线程的 `WaitRelayGrant(1 ms)` 会被挡到该 RPC
  返回。实测（本机假信令）不影响 1 s 判据，但**跨大西洋/丢包严重时它仍是一个上限**，将来把
  打洞的 RPC 与中继的取票拆成两条信令连接（或给 Client 两把锁）才能彻底消除。
- **join 的上限**：取消检查点最粗的一处是"一个 STUN 候选"（≤800 ms）与"一次信令 RPC"
  （≤3 s）。正常路径 join ≤50 ms；极端情况下中继赢家的会话建立最多被推迟一次 RPC 的时间。
- **客户端打洞腿没有取消**：`P2pChannel.attempt` 没有中止信号，中继赢下之后手机侧那条腿还会跑完
  自己的预算（结果由竞速层关掉 socket）。它不挡出画面，但会多花蜂窝流量。
- 真机 5G 三步 DEFERRED（见上）。

## 交付物

| 项 | 值 |
| --- | --- |
| 分支 | `feat/NYCD-170-punch-relay-concurrent`（从 `3cc4c663` 起） |
| 代码提交 | `d0eb2f84`（其后的提交只改本报告） |
| 构建目录 | `D:/CapyData/build/nycd170/{mingw,win_media}`（仓库外） |
| 宿主二进制 | `D:/CapyData/build/nycd170/win_media/nycdesk_host.exe`，sha256 前 16 位 `b135eed08b7df2b1` |
| 工作树 | `C:/Users/DHL/.capy/worktrees/jam_01M97MMA7CN9TNDKBV4EF5RXGC/repo`（**本线程仍指向它**，合并后由 Captain 清理；临时用来量 dup 基线的 `D:/CapyData/work/nycd170-base` 已删） |

## 收尾

- 未 push、未开 PR、未合并、没删分支。
- `dup_baseline.json` 与 `rules.lock.json` 未动（`ratchet=stale` 是预期，交合并者刷新）。
