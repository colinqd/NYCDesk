# NYCD-178 桌面主控端的「信令服务器」模式

## 1. 结论

桌面主控端现在**真的**能经信令服务器连上被控端，而且是本机两端真实进程跑出来的，不是回显通道：

- FFI v1.21（ABI `0x00010015`）新增 `nycdesk_connect_via_signaling` / `nycdesk_signaling_info` /
  `nycdesk_signaling_server` / `nycdesk_signaling_endpoint`；
- 解析流程不再只活在 CLI 的 lambda 里，抽到 `native/common` 一份（`ResolveViaSignaling`），CLI 与 FFI 调同一份；
- 配对页第三分段「信令服务器」可用（服务器地址 + 配对码 + 状态行，pin / 本次通道 / 来源进「详情」）；
- 端到端：桌面 App 经 `100.27.204.28:8443` 打洞连上被控端，`session_link=udp`、`video_rx frames=164`、
  主控窗口截图上写着「服务端 pin 已验证（来源：服务器下发（lookup））」。

门禁 **10/10 PASS**、`--selftest` **44/44**；dup `20802/1389596 cap=20844 headroom=+42`（黄，见 §6.1）。

## 2. 交付物

分支 **`feat/NYCD-178-desktop-signaling`**，从 main `931cb984` 起，本地提交、**未 push、未开 PR**。

### 2.1 原生

| 文件 | 内容 |
|---|---|
| `native/common/include/nycdesk/signaling/bootstrap_outcome.hpp` | 纯判据：`BootstrapStage`(:28)、`SignalingFailure` 13 类(:39)、`ClassifySignalingFailure`(:57)、`SignalingFailureText`(:61)、`ValidateSignalingArguments`(:67) |
| `native/common/src/signaling/bootstrap_outcome.cpp` | 分类实现；`kInvalidArguments`/pin/链不完整/码错/限流/未登记/不可达/超时/中继/身份拒，各一句能照做的话(:121-147) |
| `native/common/include/nycdesk/signaling/session_bootstrap.hpp` | `BootstrapRequest`/`BootstrapResult` + 「连哪、凭什么身份、走哪条路」的契约 |
| `native/common/src/signaling/session_bootstrap.cpp:63` | `ResolveViaSignaling`：dial → 推送泵 → lookup → 候选选择/竞速 → register → connect → 中继票 |
| `native/ffi/nycdesk_ffi.h:280,305,309,310` | 四个新导出；ABI `0x00010015`(:51)、`kVersionString="1.21.0"` |
| `native/ffi/nycdesk_ffi.cpp:1360` | `SessionPrepare` 钩子：解析在**会话线程**里跑，失败按 6 类映射成 FFI 错误码；打洞用共享 `SteadyClock`，`signaling_client` 存活于 `State` |
| `native/client/main.cpp:1158` | 原来那段 ~270 行信令 lambda 换成调 `ResolveViaSignaling`，stdout 契约行（`transport_choice=`、`candidate_race`、`pairing_ok`、`session_pin_source=lookup`…）一条没少 |
| `native/common/include/nycdesk/session/client_runner.hpp` + `src/session/client_runner.cpp` | `ClientConfig::on_link`：通道结论由会话层事后纠正（申请了中继但没票、回落直连只有它知道） |
| `native/common/CMakeLists.txt:64`、`native/win_media/CMakeLists.txt:201,206` | 新源文件入对应工程（`session_bootstrap.cpp` 依赖平台 TLS，只进平台工程） |
| `tests/native/signaling_bootstrap_test.cpp` | **15 例**，套件名 `signaling_bootstrap`；注册在 `native/CMakeLists.txt:184`（源）与 `:360`（套件表） |
| `tools/test/signaling_ffi_e2e.py` | ctypes 直调 C ABI 的验收脚本（`--no-texture` 可关纹理） |

### 2.2 桌面端（Dart）

| 文件 | 内容 |
|---|---|
| `lib/native/ffi.dart` | `connectViaSignaling`/`signalingInfo`/`signalingServer`/`signalingEndpoint` + `SignalingSnapshot`/`SignalChannelCode` |
| `lib/native/desktop_native.dart` | 抽象类默认值（老 DLL ⇒ `supportsSignalingConnect=false`）+ `FfiDesktopNative` 覆写 |
| `lib/src/pairing/pairing_gateway.dart:391,459,462` | `pairViaSignaling` 契约、`signalingCapable`、Demo 网关的预览实现、`SignalingPairingRequest`/`SignalingInfo` |
| `lib/src/pairing/ffi_pairing_gateway.dart:161,164` | 生产实现：先验「本端有没有服务器 pin」再拨号，握手收尾与直连共用 `_finish` |
| `lib/src/pairing/pairing_controller.dart:228,92` | `submitViaSignaling`、`errorDetail`（原生原话优先于 wire 码） |
| `lib/src/pairing/pairing_page.dart:805,881,895,908` | 第三分段、服务器/码字段、状态行 `pairingSignalingStatus`、详情里的「服务端 pin / 本次通道 / 来源」 |
| `lib/src/connect/signaling_server_memory.dart`（新） | 「上次用的信令服务器」`signaling-last.json`；目录规则借 `ServerBookPaths`，不重写第二份 APPDATA/XDG 判据 |
| `lib/src/shell/app_shell.dart` | 转发 `autoSignaling` / `signalingMemory` 到它自己构造的 `PairingPage`（**缺口：这里之前没接线，见 §5.1**） |
| `lib/main.dart:97-108,340,483` | `NYCDESK_AUTOCONNECT` 支持 `码@服务器:端口`，`autoSignaling` 一路传到配对页 |
| `lib/src/connect/link_mode.dart`、`lib/src/pairing/pairing_error_text.dart` | 桌面主控的信令从「本端暂不支持」改为可用；老库仍给专用文案 |

测试：`test/{link_mode,pairing_page,ffi_pairing_gateway,info_tips}_test.dart` + `test/support/pairing_fakes.dart`
（新增 8 条信令网关用例：5 个失败态 + 成功态 + 无入口 + 无 pin）。

### 2.3 文档

`docs/ui-ia.md` §4 能力表与结论段、§7 验收段；`DOC/STATUS.md` 的「三端连接界面」行（缺口从
「桌面主控的信令 lookup」删掉，写明自 NYCD-178 起已补）。

截图：`renders/NYCD-178/main-window-connected-via-signaling.png`、`renders/NYCD-178/pairing-signaling-mode.png`。

## 3. 验证（命令 + 输出）

### 3.1 编译与单测

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` | `CMAKE_BUILD_PARALLEL_LEVEL=3 bash tools/build/build_win_media.sh` | 0 告警。**必须限并行**：默认全并行在此机器上是 C1060 堆空间不足，会伪装成编译失败 |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input -j 1` | **100% tests passed, 0 tests failed out of 87**（127.42 s，`~/.capy/work/nycd178/ctest.log`） |
| 新套件 | `nycdesk_tests.exe --filter=signaling_bootstrap` | **15 个，失败 0** |
| Flutter | `flutter analyze` | **No issues found** |
| Flutter | `flutter test -j 1` | **716 通过 / 2 跳过**，`All tests passed!`（基线 706/2；合入 main 后复跑） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**（dup yellow：`20802/1389596 cap=20844 headroom=+42`，见 §6.1） |
| 自测 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |

### 3.2 本机端到端（两端真实进程，跨进程）

被控端（自己起的独立实例，端口 7813、独立配对码 `JBBQNK7E`、`--profile test` 隔离用户状态）：

```
nycdesk_host.exe --profile test --settings-file .../host-settings.json --pair-code JBBQNK7E \
  --identity-dir .../identity --serve --video --listen 0.0.0.0:7813 \
  --via-signaling 100.27.204.28:8443 --tls-pin b4dda2d5… --require-code JBBQNK7E --fps 20 --bitrate 2000
```
日志 `host-acc.out`：`session_link=udp … rtt_ms=20`、`srp_ok`、`session.start link=udp`、
`keyframe_force reason=first_frame_session_start`。

客户端（三条路都过一遍）：

1. **桌面 App（本轮的主交付）**，`NYCDESK_AUTOCONNECT="JBBQNK7E@100.27.204.28:8443"`：
   ```
   session_tls=1.3 role=client transport=relay peer_pin=3520aacb…
   session_link=udp local=58.58.42.170:51048 remote=192.168.110.228:51049 rtt_ms=224
   video_rx frames=164 keyframes=11 dropped=0 decode_errors=0
   ```
2. **FFI 直调 C ABI**（`tools/test/signaling_ffi_e2e.py`）：
   ```
   connect_via_signaling rc=0
   signaling used=1 server_pin_verified=1 lookup_ms=246 channel=打洞 candidates=1/1 session_pin_from_lookup=1
   server=100.27.204.28:8443 endpoint=192.168.110.228:7813
   first_frame_ms=4328 frame=1920x1080
   PASS：桌面主控经信令连上被控端并收到首帧
   ```
3. **CLI**（验证抽取公共段没把 CLI 弄坏）：
   `transport_choice=direct candidates=1 dialable=1`、`candidate_race winner=… elapsed_ms=18`、
   `pairing_ok … tls=1.3`、`session_pin_source=lookup`、`session_link=udp`、`video_rx frames=71`。

两端端口对得上（客户端 `59799↔59801`、App `51048↔51049`），不是各自连到别人。

`NowMs()` → `SteadyNowMs()` 这次重构之后又完整跑了一遍 §3.2 第 2 条（宿主重启、`signaling_state online` 后连接）：
`rc=0`、`used=1 server_pin_verified=1 lookup_ms=242 channel=打洞 session_pin_from_lookup=1`、
`first_frame_ms=5328 frame=1920x1080`、`PASS`（`~/.capy/work/nycd178/ffi-acc5.out`），
说明去重没碰坏链路。

### 3.3 界面上屏（截图 + OCR 回读）

设备没有远程桌面、本会话也读不了图，所以用 Windows OCR（`Windows.Media.Ocr`）把截图文字读回来当证据：

- 主控窗口：`192.168.110.228:7813 / 原生会话（FFI）· TLS 1.3 · 服务端 pin 已验证（来源：服务器下发（lookup））/
  会话进行中 / 常驻会话 / 原生纹理已注册 / 屏 1920x1080 / 断开连接`；
- 配对页：`连接方式 直连|信令服务器`、`信令服务器 100.27.204.28:8443`（预填自 `signaling-last.json`）、
  `配对码 AAAAAA`、`详情` 里「服务端 pin 已配置（b4dda2d5…，1 条）/ 本次通道 尚未连接 / 会话通道 TLS 1.3」。

## 4. 红 → 绿（原文）

1. **原生分类**：把 `bootstrap_outcome.cpp` 的 `PinMismatch → kServerPinMismatch` 改成 `kServerUnreachable`，
   `nycdesk_tests.exe --filter=signaling_bootstrap` 报 `用例 15 个，失败 1 个，断言失败 3 处`；还原后 `15 个，失败 0`。
2. **Dart 安全前提**：把 `ffi_pairing_gateway.dart` 里 `if (request.serverPin.isEmpty)` 改成
   `if (false && request.serverPin.isEmpty)`，`flutter test test/pairing_page_test.dart` 报
   `信令：没有服务器 pin 就拒绝（不校验服务端等于谁都能冒充） [E]`；还原后 54/54。
3. **界面能力位**：`link_mode_test.dart` 里把 `controllerSignaling` 改回 `false`，
   「桌面主控：信令可用」那条立即变红（断言读的就是能力位，不是文案）。

## 5. 过程中修掉的两个真实缺口

### 5.1 `AppShell` 没转发 `autoSignaling`，真实进程把「码@服务器:端口」当直连

第一次启动真机 App 时日志是 `session_link=direct remote=100.27.204.28:8443` + `srp_failed code=SRP_TIMEOUT`：
`NycDeskApp.build` 只在 `session == null` 那条分支把 `autoSignaling` 交给 `PairingPage`，
而真实进程有 `controlled`，走的是 `AppShell`，那儿没这个参数。补上后同一命令
`session_link=udp` 打通。**这类缺口 widget 测试看不见**（测试走的是 `session == null` 分支）。

### 5.2 「上次的信令服务器」在真实壳里不落盘

同一条分支上 `signalingMemory` 也没转发，于是记忆只在测试里成立。补上后
`%APPDATA%\nycdesk\signaling-last.json` 真的写出了 `{"schema":1,"server":"100.27.204.28:8443"}`，
下一次启动配对页预填到了同一个地址。

## 6. 缺口 / 未做到

### 6.1 dup 余量：+286 → 一路吃穿 → 补回 +42（黄）

```
合 main 前：FAIL dup tokens=20889/1388950 cap=20834 headroom=-55   input_digest=939533821f65
             （基线 931cb984：PASS 20390/1378430 cap=20676 headroom=+286）
合 main 后：FAIL dup tokens=20851/1389657 cap=20845 headroom=-6
最终      ：PASS dup tokens=20802/1389596 cap=20844 headroom=+42    input_digest=486e7856c990（yellow）
```

- **基线只剩 +286**（比例制上限 = 1.5% × 总 token），`+1586` 行的批次把它吃穿。工具列出的 10 个重复块
  **全是既有文件**（`apply_test.go` 127、`socket_linux↔socket_win` 84/81、`ecdsa_verify↔ffi_smoke_test` 82、
  `main.cpp↔client_runner.cpp` 70 …），没有一块是这次整段抄出来的。
- 补回来的三处**都是真去重**，不是抬阈值、不是刷基线：
  1. `signaling_server_memory.dart` 的 APPDATA/XDG 判据改成借 `ServerBookPaths`（两份判据必然漂移）；
  2. 三条信令用例重复的前置动作抽成 `pumpSignalingPage`；
  3. `session_bootstrap.cpp` 里我手写的 `NowMs()` 换成 `nycdesk/common/clock.hpp:30` 的 `SteadyNowMs()`——
     那份注释写的正是「两个壳各写一份 duration_cast 是 NYCD-95 的来源」，删掉的是与
     `candidate_race.cpp` 的 40 token 重复块，也是这一批里**唯一真正**的重复代码。
- **仍是黄色（< 200）**，下一批开工前先补余量，两条都已定位、都不在本任务书清单里：
  1. `native/client/main.cpp:1331-1345` 与 `native/ffi/nycdesk_ffi.cpp:1428-1441` 的「每轮一条新票」打洞选项
     近乎逐字重复（约 48 token）→ 抽 `signaling::MakePunchOptions()`；
  2. `pairing_page.dart` 新增行式设置项与 `settings_page.dart:198/465/1334` 同一套行模板重复（42–44 ×3）
     → 抽公共行组件。两条合起来约 130 token，能回到 +170 左右。
- 本轮**刷新了 dup 棘轮基线**（`tools/ci/dup_baseline.json` → `20802/1389596/+42`，
  `input_digest=486e7856c990`）并按仓库规矩重签了 `tools/ci/rules.lock.json`
  （`rules_guard.py --update-lock --why`），**阈值与 cap 公式一个字符没动**。

### 6.2 `kConnect` 阶段的非超时失败被归成「未预期的错误」

三次 App 启动里有一次（01:49:27）失败，界面原话「信令解析失败：服务器返回了未预期的错误」——
`SignalingFailure::kInternal`（`native/common/src/signaling/bootstrap_outcome.cpp:109`）。
同一参数下一次就成功，**复现不到第二次，根因未定**。当时被控端日志只有
`tls: 服务端握手读记录失败（对端不是 TLS，或已关闭）`（候选竞速的探活本来就会这样），
不足以把那次失败钉到某一跳。**按观察到的缺口记录，没有为了好看去改映射**——
`kConnect` 现在把非 `Timeout` 一律算 kInternal，用户看到的那句话帮不上任何忙，
下一步应先在 `ResolveViaSignaling` 里把 kConnect 的 `Status` 打进错误文案再决定映射。

### 6.3 服务端 pin 的来源

桌面端**没有**签名的 pin manifest 时一律不连（`ffi_pairing_gateway.dart:168`），这是刻意的：
「不校验服务端的信令」等于让任何人告诉你被控端在哪。本机验收用的是
`NYCDESK_DEVTRUST=on` + 手工 devtrust 文档（构建里打印 4 行刺眼告警），**只适合开发/联调**。
生产要一条签过名的 manifest 才有 pin；这一条与 NYCD-124 的 manifest 链共用，本轮没做。

### 6.4 未验证

- **Linux**：`native/client` 只在 `native/win_media/CMakeLists.txt:411` 定义，Linux 不构建 CLI，
  也就没有 `session_bootstrap.cpp` 的 Linux 链接面；本轮**没有 Linux 构建/ctest 证据**。
- **Android**：`apps/android` 一行没动（任务书要求），Android 主控+信令与桌面被控的既有能力不受影响，也未复跑。
- **真机**：没有碰任何手机，DEFERRED。
- **副作用**：早期一次 `--profile prod` 启动在 `%LOCALAPPDATA%\NYCDesk\host-identity.pfx` 留了本机身份
  （这是每机身份的**正常**位置，不是垃圾文件）；本轮验收全部用 `--profile test`，
  测试用的 `identity/`、`host-settings.json` 都在 `~/.capy/work/nycd178/` 下，没写进用户目录。
- App 的常驻会话默认 15 s 一轮（`config.receive_sec` 未设时取 `timeout_ms`），到点结束再重连。
  这是既有行为、不是本轮引入；截图那次显式 `NYCDESK_RECEIVE_SEC=600` 让它保持一段。

## 7. 用户要在桌面端填什么

「连接方式」切到**信令服务器**，然后在**信令服务器**填 `host:端口`（如 `100.27.204.28:8443`），
在**配对码**填被控端当前的 6/8 位码（也支持直接粘 `码@服务器:端口`，会自动拆到两个框里），点「连接」；
「服务端 pin」和「本次通道」在「详情」里——**这台机器上没有签名 pin manifest 时点不动是设计如此**，
开发机可以 `NYCDESK_DEVTRUST=on` + devtrust 文件跑联调。剩余最大缺口是 §6.1 的 dup 余量与 §6.3 的生产 pin 来源。
