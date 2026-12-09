# NYCD-202 已信任地址再连必失败（TOFU 复用 / 关链误报）

## Outcome

**修好了，模拟机两端都有原文。** 「第一次连一台新地址能成功、存成已信任之后再连几乎必失败」不是 TOFU 判定错，也不是 TLS 上下文没重建：是宿主 `--serve` 在**每条会话结束时关掉监听 socket**，失败后还先睡 200ms 起翻倍的退避再重开。直连有两条 TCP（探测只看证书、会话才建链），已信任地址没有确认框，第二条几乎紧接第一条拨出，正好落进「端口关着」的窗口 —— 排队中的连接被 `closesocket` 打成 RST，App 看到 `SSLHandshakeException: connection closed`。改成**监听只开一次、活到进程结束**，并把「探测在认证前离开」记成 `session.cancelled`（不是认证失败、不进退避）。

### 复现（AVD `nycdesk-test`；本机宿主 `127.0.0.1:479*`，App 经 `adb reverse` 访问）

**App 侧失败原文（改前，APK 0.5.2 / versionCode 502，宿主 0.5.2 原版）：**

```
W NycDeskMain: direct connect failed: 建立会话通道：SSLHandshakeException: connection closed ← EOFException: connection closed
```

界面同屏：`失败于：建立会话通道（直连）`（截图 `reports/evidence/NYCD-202/shot-before-failure.png`）。
紧接着的宿主原文（同一时刻，`host-before-reconnect.log`）：

```
serve_session_end index=7 status=Internal
host: 会话以 Internal 结束，3200ms 后重新等会话（长驻模式）
...
port=47920                     ← 每条会话结束后重新 bind 一次
```

**对照：同一条宿主 + 与 App 完全同序列的客户端（探测 → 等/不等 → 会话）。**
首连等价于用户点确认框（delay 1500ms）成功；已信任再连（delay 0ms）失败：

```
== BEFORE FIX：首连（等价于用户点确认框，delay 1500ms）
before-first probe=ok pin=bf1632dc…
before-first session=ok delay_ms=1500 session_ms=30
== BEFORE FIX：已信任再连（无确认框，delay 0ms）
before-second probe=ok pin=bf1632dc…
before-second session=FAIL delay_ms=0 session_ms=2 java.net.ConnectException: Connection refused
before-third  probe=ok …
before-third  session=FAIL delay_ms=0 session_ms=4 java.net.ConnectException: Connection refused
```

宿主同一份日志里 `port=` 出现 **4 次**（每场会话一次），退避 400 → 800 → 1600ms 递增（`host-before-pair.log`）。
完整原文：`before-repro-client.log`、`host-before-pair.log`、`app-before-reconnect-failure.log`、`host-before-reconnect.log`。

**改后同一场景（APK 含本分支；新地址 47925）：**

```
I nycdesk : srp_ok role=client
I nycdesk : direct_connected addr=127.0.0.1:47925 first_use=true identity=tofu     ← 首连（弹框确认后）
… 杀掉宿主（会话断开）→ 重启宿主 → 返回连接页 → 再连 …
I nycdesk : srp_ok role=client
I nycdesk : direct_connected addr=127.0.0.1:47925 first_use=false identity=tofu    ← 已信任再连，成功
```

宿主对应时段（`host-after-reconnect.log`）：

```
port=47925                                          ← 整个进程只报一次
session_cancelled reason=closed-before-auth role=host
serve_session_end index=1 status=Ok
srp_ok method=srp6a group=rfc5054-2048 role=host peer=nycdesk-android
{"event":"session.start","timestamp":"…","role":"host","transport":"tls","link":"direct"}
```

同一宿主连做 6 次「探测后 0ms 就连会话」：`session_ms=23/26/28/26/28/26`，全部成功（`after-repro-client.log`）；
改前同样连做会逐次变慢直到 5s 级（修复第一步后的实测：222→819→3217→5029ms，见「根因」第二段）。

## 根因

`--serve` 的循环是「`RunHost(config)` 跑一场 → 回来 → 睡退避 → 再 `RunHost`」，而 `RunHost` 自己
`OpenListener` 并在返回时销毁它。于是**会话之间端口是关的**，且非 Ok 收尾要先睡 200ms（翻倍封顶 5s）才重开。

直连的 App 每次连接做两件事：`DirectProbe.identity()`（TLS 握手取证书指纹，然后立刻关）和
`SessionClient.connect()`（钉住指纹建会话）。对已信任地址，两步之间没有任何用户交互，间隔是毫秒级；
探测在宿主看来是一场「客户端一条 SRP 消息都没发就关了」的会话结束（`Internal`），于是：

1. 探测一结束，监听被关闭、进入 200ms 退避；
2. 会话那条 TCP 几毫秒后到达 —— 要么端口已关（`Connection refused`），要么排在旧 listener 的 backlog 里，
   随后 `closesocket(listener)` 把排队连接打成 RST（`SSLHandshakeException: connection closed`，JSSE 把 RST/EOF 都报成这个）。

首连之所以成：用户在「首次连接」确认框上停留的时间远大于 200ms，宿主早已重新开好监听。

**第二层（修完第一层才露出来）**：探测被当成失败会话，每探一次退避翻倍。监听不再关之后不再报错，
但第二、三、四次会话要排队等 200→400→…→5000ms（实测第 4 次 `session_ms=5029`，逼近客户端握手超时），
所以「认证前离开」必须与「真的认证失败」分开。

## 逐条证伪任务书里的四条可疑方向

1. **「TOFU 指纹对不上时客户端静默关链」——否。** 判定在 `TofuStore.decide`（`TofuStore.kt:59-70`），
   `DirectPin.decide` 把它翻成 `Changed`，`DirectLink.open` 直接返回带新旧指纹的 `Refused`（`DirectLink.kt:86-95`）；
   会话一跳还有 `TlsIdentityChangedException` / `TlsPinMismatchException`（`TlsPin.kt:236-296`）与文案映射（`DirectLink.kt:128-141`）。
   本次失败日志是 `first_use=false`（MATCH）之后、在 SESSION 阶段「关链」，不是身份判定。
2. **「信任只在本次进程生效，第二次走了另一条代码路径」——否。** `DirectPinStore` 落 SharedPreferences 的
   `direct_pins`（`DirectPinStore.kt:20-40`）；同一条 `DirectLink.open` 服务首连与再连，首连只多一个 `confirm`
   （`DirectLink.kt:103-120`）。改前改后的 App 日志分别是 `first_use=true/false`，都走同一函数。
3. **「已信任就跳过 SNI/ALPN」——否。** `SessionClient.establish` 里 `applySessionRoute(ssl)` 在
   `startHandshake` 之前**无条件**调用（`SessionClient.kt:684-691`），与 pin 是否为空无关。
4. **「宿主第二条连接没重建 TLS 上下文」——TLS 层不成立。** 每条 accept 都新建
   `SchannelServerProvider` 并重新 `AcquireServerCredential`（`native/win_media/tls_schannel_server.cpp:214`、
   `:248`）；且失败的那条连接**连一条 TLS 记录都没发出去**（宿主日志里没有它的 `session_tls=` 行）。
   真正没重建的是更外面那一层：**监听 socket**。

## 改法

- `native/common/include/nycdesk/session/host_runner.hpp:74` — `HostConfig::listener`（非拥有）：长驻循环把监听借给 `RunHost`。
- `native/common/include/nycdesk/session/host_runner.hpp:329` / `native/common/src/session/host_runner.cpp:4951` — 新增
  `RunHostServe`：`serve=false` 等价一次 `RunHost`；`serve=true` 时**开一次监听**、循环里只跑会话，退避只限制
  「多快再取一条连接」，不再让端口消失。认证闸门与监听横幅抽成 `ValidateHostStart` / `PrintListenBanner`
  （`host_runner.cpp:608`、`:630`），一次性与长驻两条路径共用一份。
- `native/common/src/session/host_runner.cpp:670-684` — `RunHost` 用外部 listener 时不自开、不关闭。
- `native/common/src/session/host_runner.cpp:1532-1554` + `srp_handshake.hpp:143-151` + `srp_handshake.cpp:364/389` —
  `RunHostHandshake` 回填 `client_spoke`；`ChannelClosed && !client_spoke` 记
  `session_cancelled reason=closed-before-auth` 并按 Ok 收工（不进退避、不写 `auth.failed`）。说过话之后才断的仍走 `FailHandshake`。
- `native/host/main.cpp:2030` — 壳不再自己写循环，改为调 `RunHostServe(config, serve_forever, serve_backoff_max_ms)`。
- Android 文案：`DirectLink.kt:128-152`（身份变了给新旧指纹；关链单独一类）、`DirectLink.kt:175`（`linkClosedByPeer`）、
  `ConnectProgress.kt:165/177`（`closed` 先于 `handshake` 判，不再把「关链」说成「对端可能不是被控端」）。
- `docs/lan-direct.md:160` — 排障表那一行改成如实口径（旧宿主看 `serve_session_end` 后面还有没有 `port=`）。
- 未动光标/摄像头/音频；未动协议与生成物（`gen.py --check` 12 文件一致，schema_rev 26）。

## 单测（先红后绿，两处都真跑过）

**原生 `host_serve_listener_survives_between_sessions`**（`tests/native/host_serve_test.cpp:63`，注册 `native/CMakeLists.txt:181/367`）：
真 `RunHostServe` + 真 socket。探测连接关掉后**立刻**拨第二条，读到 `Timeout`（宿主已接受、在等 SRP）才算过；
旧行为下读第一拍是 `IoError`（RST）或 Dial 直接失败。

- 红（把 `RunHostServe` 临时退回旧行为：每条会话自开自关监听 + 探测后 200ms 退避）：
  `FAIL …:112 CHECK_EQ 失败: read == Status::Timeout，实际 5，期望 4`（`red-host_serve.log`）。
- 绿：`[ OK ] host_serve_listener_survives_between_sessions`，`用例 1 个，失败 0 个`（`green-host_serve.log`）。

**Kotlin 三条**（改前三条全红，改后全绿）：

- `DirectLinkTest.会话通道被对端关掉说关链，不说成认证失败`
- `DirectLinkTest.身份变了给出新旧指纹对照`
- `ConnectProgressTest.握手期被对端关链说关链，不把人引去改端口`

红：`27 tests completed, 3 failed`（`red-kotlin.log`，客户端源码临时退回 `d892bc72`）；
绿：`BUILD SUCCESSFUL`（`green-kotlin.log`）。红的一半是**整份旧源码**，不是只回退文案。

## 验收数字（最终树上）

| 项 | 结果 |
|---|---|
| MSVC `/W4 /WX` 全量 `tools/build/build_win_media.sh` | **PASS，0 告警** |
| MSVC `ctest`（win_media） | **33/33 通过**（空载重跑；首次与 Flutter/Android 并发跑时 `session_recovery` SEGFAULT，单跑通过，判定为负载 flake，见 Needs） |
| MinGW `ctest` | **88/88 通过**（基线 87，+1 新用例） |
| Android `:app:testDebugUnitTest --rerun-tasks` | **1385 通过 / 0 失败 / 3 跳过**（基线 1382/0/3，+3 新用例） |
| Flutter `analyze` + `test -j 1` | `No issues found!`；**809 通过 / 2 跳过** |
| Go `vet` + `go test ./... -race -count=1` | 全通过 |
| `gen.py --check` | `12 file(s) up to date (schema_rev=26, messages=58, errors=34)` |
| 门禁 `runall.py` | **10/10 PASS**；dup `tokens=22448 cap=22930 headroom=482` `input_digest=6583bd77ecae`（基线已重刷并重签 rules_guard）；boundary `win_media 15100 / android 15091 / linux 7341`，violations=0 |
| `runall.py --selftest` | **44/44 DETECTED** |

平台层 LOC 上限没抬（`native/win_media` 仍 15100，零余量）；新用例放在 `tests/native`，未占平台预算。

## PR

分支 **`nycd202`**，基线 `main d892bc72`。**未 push、未开 PR**（用户 2026-11-26 明令暂不同步 GitHub）。
代码 head：`1b1d2384`（本报告、证据与 dup 基线重签在其后单独提交）。提交：

- `1ca0030e` fix(host): 长驻监听只开一次，会话之间不再关端口
- `681043d9` test(host): 钉住会话之间监听存活（先红后绿）
- `a05404f3` fix(android): 握手期关链说关链；身份变了给新旧指纹
- `1b1d2384` fix(host): 认证前离开按取消收工，探测不再抬退避

产物：APK `~/.capy/work/NYCD-202/app-release-nycd202.apk`（versionName 0.5.2 / 502，apk sha256 `e7f5ad053b31a6e2…`，签名证书 SHA-256 `eaec04c8…7d29ca6`，已 `adb install -r` 到 AVD `nycdesk-test`）；宿主 `~/.capy/work/NYCD-202/nycdesk_host.exe` 同树。

## Needs

1. **合并时机由 Captain 定**（本分支只在本机）。合并时注意 `tools/ci/dup_baseline.json` 与 `rules.lock.json` 必须一起进。
2. **`session_recovery` 的负载 flake**：并发跑 Flutter/Android 时它 SEGFAULT 一次，空载重跑 33/33。
   与本改动无因果关系（该用例走 `RunHost` 一次性路径、SRP 正常谈完，不进 `session_cancelled` 分支），
   但值得另开票查；本轮未改它。
3. 真机项 **DEFERRED**（用户 2026-12-04：默认不碰任何手机）。三步验法：起一个 `--serve` 宿主 →
   手机上首次连接并确认指纹 → 断开再次连接；预期第二次不再弹框、立刻进会话，宿主日志里
   `serve_session_end` 后**没有** `port=` 行。

## Cost

一个工作日内的连续一段：AVD 上装 2 次 APK、起/停宿主十余次，MSVC/MinGW/Android/Flutter/Go 全量各 1–2 轮；
主要时间在「先红」的两轮模拟（旧宿主干净对照 + 临时回退 `RunHostServe`）与一次并发跑测试导致的 flake 复核。

## 三问

三问：必须=是；客户需要=是；缺了达不到要求=是。

## Lesson

- **监听是一条服务、一场会话两个不同生命周期的东西。** 把它们放进同一个函数里，第一次连接永远看不出问题，
  因为人类点确认框的几秒钟刚好把 bug 藏住了。
- **「探测」不是「登录」。** 把只看证书就关的连接记成认证失败，会把退避抬到 5s；端口没关时它表现为「再连很慢」，
  端口关了时它就是「再连必失败」。
- 先红后绿必须**还原整个旧行为**：只回退「监听关掉」而不回退「探测算失败」，测试会假绿（本轮实际踩到一次）。
