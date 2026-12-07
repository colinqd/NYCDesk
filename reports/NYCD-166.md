# NYCD-166 客户端 `punch_offer` 缺失：从"从不提交"到两端真走 UDP

## Outcome

分支 `feat/NYCD-166-punch-offer`（从 main `aacd061e` 起，本地提交，未 push / 未开 PR）。

**结论**：客户端"从不提交 punch_offer"不是一个原因，是五个叠在一起：

1. **Android 在 STUN 失败处提前 return**（现场主因）：`onProbed`（端点交换）在
   `if (!stun.ok) return` 之后，用户那台信令机 UDP 3478 不通时，客户端一个 `punch_offer`
   都没发，宿主的 `WaitPunchOffer` 只能空轮询到中继票先到。
2. **主控端壳没接 `ClientConfig::udp_punch`**（158 §8.4 遗留）：`native/client/main.cpp`
   在 main 上只有直连/中继两条路，`udp_punch` 从未被赋值。
3. **打洞回调里的局部 `SteadyClock` 悬垂**：`UdpStreamSocket` 持有 `Clock&`，回调返回后
   时钟析构 → 打洞成功后会话一建立，**两端同时 AV**（`0xc0000005 read@0x8`）。这条在
   main 上就有（164 的宿主接线），只是没有客户端提交过 offer，从未走到。
4. **`DialSessionOver` 把空 SNI 当参数错误**：`DialSessionOverPunchedUdp` 传 `""` →
   永远 `InvalidArgument`，打洞后的会话 TLS 一次都没启动，两端表现为"握手读记录超时"。
5. **STUN 先于端点提交**：两端的 STUN 候选链各要 2~3s，串行之后客户端"等对端 offer"
   的 3s 被对端的探测时长吃光（本机实测：客户端 `punch_offer 超时`、宿主
   `打洞超时 3000ms … 收到 0 个探测`）。

**没有**调大 3 秒预算：修的是顺序（先提交端点、再探测、探测完覆盖提交）与判死条件。

本机最终证据（真信令 + 真宿主 + 真主控端壳，回环，STUN 故意不可达 `127.0.0.1:9`）：

```
# 客户端（nycdesk_client）
stun=100.27.204.28:3478(fallback#3 from=127.0.0.1:3478 reason=unreachable)
p2p_path=udp_punched 打洞成功 peer=192.168.110.228:56295 rounds=1 probe_tx=2 probe_rx=1 ack_rx=1
path=udp_punched local=192.168.110.228:56294 remote=192.168.110.228:56295 rtt_ms=30 session=nycdesk-sess-40254886509000
session_link=udp local=192.168.110.228:56294 remote=192.168.110.228:56295 rtt_ms=30
srp_ok method=srp6a group=rfc5054-2048 role=client

# 宿主（nycdesk_host）
p2p_path=udp_punched 打洞成功 peer=192.168.110.228:56294 rounds=1 probe_tx=1 probe_rx=1 ack_rx=1
p2p=punched role=host session=nycdesk-sess-40254886509000 … stats=1/1/1 rtt_ms=30
session_link=udp local=58.58.42.170:56295 remote=192.168.110.228:56294 rtt_ms=30
srp_ok method=srp6a group=rfc5054-2048 role=host peer=nycdesk-client
```

client 退出码 0，无 crash dump；这是 **会话 TLS 已握手** 的 shape（不是明文回落）。

## 改了什么（file:line）

### 客户端提交端点（根因 1/5）

- `apps/android/app/src/main/java/com/nycdesk/app/net/P2pChannel.kt:143`：STUN **之前**
  `onLocalReady` 只发一次端点（不等 reply）；`P2pChannel.kt:172` 判死条件收紧为
  "STUN 失败**且**交换也没给出可打的对端地址"；`P2pChannel.kt:226` 成功行补
  `local=/remote=/rtt_ms=`（与宿主 `session_link=` 同一组键）。
- `apps/android/app/src/main/java/com/nycdesk/app/net/PunchExchange.kt:39` +
  `SignalingClient.kt:97`：新增"只提交、不等回复"的 `submit`/`submitPunchOffer`。
- `apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt:4917`：`buildUdpOffer`
  用同一份 `endpointOf(stun, selfLocal)` 构造端点；`:4954` 在 STUN 前提交；
  `localAddr/localPort` 不再是空串（以前对端连一个可打目标都拿不到）。
- `apps/android/app/src/main/java/com/nycdesk/app/net/StunProbe.kt:29`：`UdpIo.localPort()`
  把本端绑定端口带给打洞端点。

### 原生客户端壳（根因 2）

- `native/client/main.cpp:1134`：信令连接活到会话结束（以前 `obtain_relay_grant()` 末尾
  `Close`，punch_offer 的转推从此没人收）；`punch_clock` 放 main 作用域。
- `native/common/include/nycdesk/signaling/punch_source.hpp` +
  `native/common/src/signaling/punch_source.cpp`：`MakeClientPunchSource` —— 客户端打洞
  回调的唯一构造点（158 §8.4 的"壳里那 30 行"）。
- `native/client/main.cpp`：新增 `--stun <addr:port>`，候选链与宿主同一条
  （显式 → 信令主机:3478 → 内置兜底）。
- `native/win_media/CMakeLists.txt`：把 `punch_source.cpp` 加进平台工程（与
  `signaling_client.cpp` 同一条理由，MinGW 单测不链接它）。

**未做**：桌面 Flutter 壳走 `nycdesk_ffi.dll` 直接 `host:port`，**没有信令会话**，
既没有 punch_offer 交换也没有中继。要让它打洞必须先给 FFI 一条信令连接（新范围）。

### 生命周期与 TLS（根因 3/4）

- `native/host/main.cpp:1794`、`native/client/main.cpp:1134`：打洞时钟移到 main 作用域。
- `native/common/include/nycdesk/transport/udp_stream.hpp`、`p2p_wiring.hpp`：把
  "clock 必须活到流结束"写进 API 注释（下一次有人传局部时钟时先看到这句）。
- `native/common/src/transport/session_tls.cpp:139`：允许空 `target_name`（打洞通道没有
  DNS 名，身份由 pin 承担）；以前空串被判参数错误。
- `native/common/src/session/p2p_wiring.cpp:274`：kClient 在 STUN **之前**先 SubmitSelf，
  探测完再覆盖提交（服务端对重复提交是覆盖 + 再转推）；`:28` `OpenPunchSocket` 收成
  宿主/主控端共用的一份。
- `native/common/src/session/client_runner.cpp:1476`：主控端打洞行改用
  `FormatPunchPath`（`link_info.hpp:62`）→ `path=udp_punched local=… remote=… rtt_ms=…`。

## 红 → 绿（原文）

### A. "客户端不提交"（Android）

在修之前的行为（把 `if (!stun.ok) return` 放回旧位置）下，新用例
`P2pChannelTest.stunFailureStillSubmitsEndpointBeforeGradingStun`（`P2pChannelTest.kt:144`）：

```
P2pChannelTest > stunFailureStillSubmitsEndpointBeforeGradingStun FAILED
    java.lang.AssertionError: STUN 失败时也必须提交本端端点（punch_offer） expected:<1> but was:<0>
P2pChannelTest > stunFailureStillPunchesAndReportsBothEnds FAILED
    java.lang.AssertionError: expected:<1> but was:<0>
```

修后同两条绿；另加 `SessionPathFallbackTest.打洞失败 → 必须回落到中继`
（`SessionPathFallbackTest.kt:121`）：真 TLS 经 FakeRelay、`relay.accepted==1`、
`route==RELAY`、`udpFallbackLine` 带 `stage=stun`。

### B. 主控端日志缺地址（原生）

把 `client_runner.cpp` 那一行改回 main 原文：

```
client_punched=[path=udp_punched session=]
FAIL tests/native/p2p_host_link_test.cpp:313 CHECK 失败: HasLine(punched_line, "local=127.0.0.1:40000")
FAIL …:314 CHECK 失败: remote=127.0.0.1:40001
FAIL …:315 CHECK 失败: rtt_ms=7
```

修后：`client_punched=[path=udp_punched local=127.0.0.1:40000 remote=127.0.0.1:40001 rtt_ms=7 session=]`。

### C. 悬垂时钟（真会话，不是单测）

第一次本机 e2e（plaintext，避免把问题误归到 TLS）：两端都打出
`session_link=udp` 后立刻崩溃；宿主 crash log：
`nycdesk_host_crash fault=… code=0xc0000005 access=read address=0x8`，客户端 rc=139。
把 `SteadyClock` 移到 main 作用域后：同一脚本 client rc=0、零 crash dump（crash dump 已删）。

### D. 空 SNI

修前客户端原文：`client: 打洞通道上的会话 TLS 握手失败（InvalidArgument），改走下一级`；
宿主 5 秒后 `tls: 服务端握手读记录超时` → 打洞成功也回落直连。
修后：两端 `session_link=udp`、`srp_ok`，客户端 `path=udp_punched`。

### E. 顺序（本机实测的两次失败）

```
client: p2p_path=udp_failed stage=peer reason=对端没有提交打洞端点（punch_offer 超时）
host:   p2p_path=udp_failed failure=Timeout reason=打洞超时 3000ms：20 轮探测、目标 2 个、收到 0 个探测 / 0 个 ack
```

先提交端点后，同样的脚本两端 `p2p_path=udp_punched`（见上面 Outcome）。

## 验证数字（最终树）

| 项 | 结果 |
| --- | --- |
| MinGW ctest（`-j 1 -E local_input`） | **85/85**（基线 85） |
| MSVC `/W4 /WX` 全量构建（`build_win_media.sh`） | **0 告警**，host/client/ffi 产物齐全 |
| MSVC ctest（`-j 1 -E local_input`） | **31/31** |
| Android `:app:testDebugUnitTest --rerun-tasks` | **991 / 0 失败 / 3 跳过**（基线 988/0/3，新增 3 条） |
| 门禁 `runall.py` | **10/10**，dup `yellow`：19860 / cap 19998 / **headroom +138**，digest `84ac14c5b1f2f8c483594903eb8ed92e09bb6ffbc242e39a2b72558fad63ec1a` |
| `runall.py --selftest` | **44/44** |
| 本机回环 e2e（TLS，真信令+宿主+client） | `CLIENT_UDP_OK` + `HOST_UDP_OK`，两端 `srp_ok`，client rc=0 |

dup：没有 `--update-baseline`、没有改阈值（按纪律留给合并时刷新；本分支的 digest 已变，
棘轮显示 `stale` 是本轮不报警的原因）。headroom +138 属黄区（<200），下一批开工前
先抽公共段。

## 真机 5G 三步验法（DEFERRED，交给用户）

1. 用本分支构建宿主 + APK（本线程**未出包**、未碰任何手机），手机 5G / 热点连一次，
   跑 30 秒。
2. 宿主日志：
   `grep -E "p2p_path=|session_link=" host.log` —— 期望 `p2p_path=udp_punched` 与
   `session_link=udp local=… remote=… rtt_ms=…`；若只有 `session_link=relay`，看同一份
   日志的 `p2p_path=udp_failed stage=… reason=…`（stage 就是卡点）。
3. 手机 logcat（`adb logcat -s nycdesk`）：
   `grep -E "path=udp_(punched|fallback)"` —— 成功是
   `path=udp_punched local=… remote=… rtt_ms=…`；`stage=stun reason=stun_unreachable
   punch=punch_timeout` 说明 STUN 被拦且对端也没打出 peer-reflexive；
   若仍是 `punch_offer 超时`，把两端原文发回（这次修的就是它）。

**确认真的走了 UDP 就 grep 这几个字段（最后一行）**：
宿主 `session_link=udp local=`；客户端 `path=udp_punched local=`；两端都要有，
只有一端有不算通。

## PR

无（按用户 2026-11-26 口径：本地提交，不 push、不开 PR）。合并时的收尾：
`dupcheck.py --update-baseline` + 重签 `rules.lock.json`；`reports/stage-b-metrics.md`
是门禁重生成的，随本分支一起合。

## Needs

- 真机 5G 验证由用户跑（上面三步）。
- 桌面 FFI 壳（无信令）要不要接打洞/中继，需要另开范围拍板。
- dup 基线刷新与合并由 Captain 执行。

## Cost

本线程墙钟约 1 小时（11:23–12:21 Asia/Shanghai）；构建/测试 CPU 约 25 分钟
（MinGW 全量 + 两轮 85 用例、MSVC 全量 3 次 + 31 用例 ×2、Android 全量 ×3、门禁 ×3、
本机 e2e ×5）。无付费 API。

## Lesson

- **日志里"没有 p2p_path"先问"提交那一步执行了吗"**：判据要落在"交换被调用过"，
  不是"打洞成了"；否则一条永远不提交的路径也能靠"没有错误行"看着干净。
- **撤掉/移位一个局部变量是行为变更**：`SteadyClock` 是引用语义，回调交出的流比回调活得久。
  这类生命周期必须写进 API 注释，不能只靠调用方记得。
- **参数校验把合法输入当错误，会让整条能力静默不启动**：空 SNI 对 pin 认证的通道是合法的，
  以前那句 `InvalidArgument` 让"打洞后 TLS"从未跑起来，而日志看起来像网络超时。
- **跨进程真跑一次 > 单测十次**：悬垂时钟、空 SNI、提交顺序三个 bug 都只在真会话里出现；
  MinGW 的 `p2p_host_link` 全绿（它用测试自己的时钟、明文、进程内）。
