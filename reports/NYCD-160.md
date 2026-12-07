# NYCD-160 局域网直连：功能与界面审计 + 收尾

## Outcome

**分支 `feat/NYCD-160-lan-direct`，起点 `main@2b970962`，代码 head `926f06ed`（已自行合入 `main@f0ca1369`）**，未 push、未开 PR。
提交：`9343fa26` 功能与文档 → `28a67eae` 刷新 metrics/dup 基线并重签 lock → `926f06ed` merge main（冲突只有生成物）→ 报告提交。

**结论**：局域网直连的**主链路是完备的**——输入解析、同网段判定、2 秒拨号预算、直连优先/中继兜底、
首帧兜底、主动断开与重连，都有实现和断言（NYCD-144/157/158 打下的底子）。本次审计出的缺口集中在
**「用户能不能照着界面把话说明白」**和**「地址从哪来」**：

1. 连接页从按下按钮到首帧之间**界面一个字都不变**，失败时只有 `failed to connect to /…` 或
   `Read timed out` 这类英文原文；用户无法回答卡在探测/拨号/TLS/pin/SRP/首帧的哪一级。
2. 局域网地址只存在于 `lookup` 回包里：宿主启动横幅和桌面被控页**都不显示本机 IP**，用户得自己
   `ipconfig`，而手机上又没有入口。
3. 实际「不填服务器、直接填被控端 IP」**走不通**：输入框里的 `host:port` 是信令服务器（当前设计）。
   本次把对应的失败提示改成「这里要填信令服务器地址，不是被控端 IP」，并在文档里写明边界。
4. `docs/` 里没有一节把「输入 → 选路 → 首帧 → 断开 → 重连」串起来写；真机验法也没有落纸。

第 1、2、3（提示）、4 已修；无信令直连作为**新功能**未做（见 §7）。三端测试全绿，
真机项 `DEFERRED`，三步验法见 §6。

### §1 审计表

| # | 项目 | 现状 | 结论 | 证据（file:line） | 本次 |
|---|---|---|---|---|---|
| 1 | 输入：只给码用上次服务器 | 有：`ServerBook.selectedServer()` 优先，端点配置兜底 | 完备 | `MainActivity.kt:4063`（attemptConnect）、`:4144`（resolveServer）、`MainActivity.kt:1208` 文案 | 不改 |
| 1 | 输入：`码@主机:端口` 用串里的地址并记住 | 有：解析后 `ServerBook.upsert(..., persist=true)`，回写高级区 | 完备 | `ConnectCode.kt:102`、`MainActivity.kt:4072-4078` | 不改 |
| 1 | 输入：地址非法/端口缺失/多个 `@` 的报错可照做 | 有：缺端口/端口非数字/越界/`@` 数量都点名 | 完备 | `ConnectCode.kt:106-123,140-159`；单测 `ConnectCodeTest` | 不改 |
| 1 | 局域网下**不填服务器、直接填内网 IP:端口** | 走不通：`host:port` 语义是**信令服务器**；被控端地址只能由 `lookup` 下发 | **缺失（设计边界）** | `MainActivity.kt:1170`（服务器行）、`:4431`（必连 SignalingClient）；文档 §1 | 改提示 + 写文档；功能不做 |
| 2 | 同网段判定 | 有：RFC1918/CGNAT/链路本地，前缀感知；公网照旧直连 | 完备 | `CandidateRouting.kt:63-99`；单测 `CandidateRoutingTest` | 不改 |
| 2 | 探测/拨号超时 | 有：局域网 2 s、公网/中继 6 s | 完备 | `CandidateRouting.kt:52,78`、`SessionClient.kt` connectTimeoutMs | 不改 |
| 2 | 直连失败回落 | 有：`DirectFirst`，仅连接层白名单回落，票据留后备 | 完备 | `SessionPath.kt:92-118,141-196`；`SessionPathFallbackTest` | 不改 |
| 2 | 失败原因出现在界面（不只日志） | 部分：不可达有整句文案；拨号/握手超时是英文原文 | **半截 → 已补** | 新 `ConnectProgress.kt:54-96`；`MainActivity.kt:4588-4591` | 改 |
| 3 | 连接中/已连接状态与进度（配对→认证→首帧） | 原先只有灰按钮；会话页有面板 | **半截 → 已补** | 新 `ConnectStage` 六级 + `connectStatus` 行；`MainActivity.kt:4392-4408, 4432-4548` | 改 |
| 3 | 失败时一眼看出卡在哪一级 | 原先只有 `phase="信令"/"会话通道"` 且只影响 pin 文案 | **半截 → 已补** | `MainActivity.kt:4588`「失败于：<级>」+ `failureHint` | 改 |
| 4 | 首帧超时提示 / 黑屏自愈与读数 | 有：占位每秒刷「收帧/首帧/drop/解码器」，IDR 兜底退避重问 | 完备（文案仍是 `PARTIAL/H.264` 开发者口径，未改） | `view/VideoDiagText.kt:21,42-60`、`media/FirstFrameWatchdog.kt:23-91`、`MainActivity.kt:4910-4953` | 不改 |
| 5 | 主动断开释放会话（宿主 `session.done`） | 有：关 socket；宿主每条退出路径都发 | 完备（e2e 实测） | `MainActivity.kt:6356,6419`；`host_runner.cpp:1167,3910,4159-4179,4209`；§5 | 不改 |
| 5 | 同网段重连不再走中继 | 有：每次重连重新 `lookup` + 可达性判定，同网段仍 `DirectFirst` | 完备 | `MainActivity.kt:4431-4518`；`CandidateRoutingTest` | 不改 |
| 5 | 切换网络后的重连路径 | 有：重连时重新读本机网卡（`localV4()`） | 完备 | `MainActivity.kt:4442`、`CandidateRouting.kt:118`；`CandidateRoutingTest`「移动网络下不许直连」 | 不改 |
| 6 | 信令 pin/TOFU、身份变化提示 | 有：手填 > 验签 manifest > TOFU；变了提示+继续 | 完备 | `ServerIdentity.kt`、`TofuStore.kt`、`MainActivity.kt:4370-4387` | 不改 |
| 6 | 空 pin 是否安全 | 有明确口径：空 pin + 码 → TLS 不钉身份，由 SRP 认；两者都无才拒绝 | 完备（残余风险已写文档） | `SessionTransport.kt:84-140`、`SessionChannel.kt:62-138`；`docs/lan-direct.md` §7 | 写文档 |
| 7 | 宿主 `--serve` 多次连接、端口复用、单会话 | 有：固定端口复用；会话结束回到 accept；单会话 | 完备（e2e 实测） | `native/host/main.cpp:1900-1910`、`host_runner.cpp:211-230`；§5 | 不改 |
| 7 | 第二会话被拒时界面怎么说 | 原先：第二条 TCP 进 backlog，客户端 TLS 读超时 → `Read timed out` | **半截 → 已补** | `ConnectProgress.kt:89-92`「一次只服务一条会话」 | 改 |
| 7 | 宿主可观测（用户抄哪个地址） | 原先只有 `port=`/`spki_pin=`，没有本机 IP | **缺失 → 已补** | `host_runner.cpp:371-376`、`lan_address.hpp:93`、`host/main.cpp:1256` | 改 |
| 8 | `docs/` 局域网直连章节与代码一致 | 没有专门章节 | **缺失 → 已补** | 新 `docs/lan-direct.md`；`docs/relay.md` §4、`docs/controlled-mode.md` §1 交叉引用 | 改 |

### §2 改了什么

**A. 连接分级与失败解释（Android）**
- 新 `net/ConnectProgress.kt`：六级 `ConnectStage`（PREPARE/SIGNALING/LOOKUP/ROUTE/CHANNEL/FIRST_FRAME）
  与 `failureHint`——信令超时/被拒、直连超时、中继超时、TLS 握不上手、被控端未监听各一句能照做的
  话；身份类失败（`TLS_PIN_*`、`SRP`、`AUTH_FAILED`、`PAIR_CODE`）**原样交还**，不许洗成网络问题。
- `MainActivity.kt:4392` 新增 `setConnectStage`，在 `:4432/4436/4441/4518/4548` 逐级推进；
  `:4588` 失败后保留「失败于：<级>」；`:4591` 把英文原文换成解释句（日志仍留原文）。
- 用户看到的是：`正在连接信令服务器：host:port…` → `正在核实配对码…` → `正在判定直连是否可达…`
  → `正在建立会话通道：192.168.110.228:7812…`；失败时 `失败于：建立会话通道` + 一句处置。

**B. 宿主启动横幅打印局域网地址（native）**
- `host_runner.hpp:65-68` 新增 `HostConfig::lan_ipv4`；`host_runner.cpp:371-376` 在 `port=`/`link_armed`
  之后逐条打印 `lan_addr=<ip>:<port>`（端口取**内核分配后的真实端口**）。
- `lan_address.hpp:93` 新增纯函数 `LanIPv4Candidates`：过滤回环/APIPA/通配/组播、去重；
  `host/main.cpp:1256` 填充。单测 `protocol_codec_test.cpp:746-760`。

**C. 桌面被控页显示本机地址（Flutter）**
- 新 `controlled/lan_addresses.dart`（纯函数，与 native 同口径）；`controlled_page.dart:86,92-110`
  异步探测，`:385-391` 新增「本机地址」值行（`Key('controlledLanAddr')`）。探测不到写
  「未探测到，可运行 ipconfig 查看」，不拿回环顶上。

**D. 文档**
- 新 `docs/lan-direct.md`：链路图、输入语义（含「host:port 是信令服务器」的边界）、选路判据、
  界面每一级状态、首帧/断开/重连、安全口径与残余风险、排障表、真机三步验法。
- `docs/relay.md` §4、`docs/controlled-mode.md` §1 加交叉引用。

### §3 红 → 绿（原文）

**A. ConnectProgress（先骨架后实现）**
```
ConnectProgressTest > 每一级都有用户能读的名字，进度行带上目标地址 FAILED
ConnectProgressTest > 中继超时不许说成局域网问题 FAILED
ConnectProgressTest > 连接被拒分成服务器没起来与被控端没监听 FAILED
ConnectProgressTest > 直连被控端超时要说清同一个 WiFi 与单会话 FAILED
ConnectProgressTest > TLS 握不上手要说可能不是被控端 FAILED
ConnectProgressTest > 信令拨号超时要说清这里填的是信令服务器 FAILED
8 tests completed, 6 failed
BUILD FAILED
```
实现后同一命令：`23 actionable tasks`，`BUILD SUCCESSFUL`；全量 Android 见 §4。

**B. `LanIPv4Candidates`（把过滤判据改成 `if (false)` 再跑）**
```
[ RUN      ] protocol_codec_lan_ipv4_banner_candidates
  FAIL protocol_codec_test.cpp:751 CHECK_EQ 失败: banner.size() == ...(2)，实际 6，期望 2
  FAIL protocol_codec_test.cpp:757 CHECK 失败: LanIPv4Candidates({"127.0.0.1"}).empty()
[  FAILED  ] protocol_codec_lan_ipv4_banner_candidates（2 处断言失败）
```
还原后：`[       OK ] protocol_codec_lan_ipv4_banner_candidates`，`用例 1 个，失败 0 个`。

**C. Dart `lanIpv4`（把 `a == 127` 从过滤条件里去掉）**
```
Actual: ['127.0.0.1']
test\lan_addresses_test.dart 36:5
00:00 +1 -2: Some tests failed.
```
还原后：`00:00 +2 … +4: All tests passed!`

**D. 宿主 `lan_addr`（改前不存在）**
```
lan_addr in prior host_runner: 0
lan_ipv4 in prior header: 0
```
改后实跑（§5）：`lan_addr=192.168.110.228:39161`、`lan_addr=172.22.176.1:39161`。

### §4 验证数字（本树实测）

| 项 | 命令 | 结果 |
|---|---|---|
| Android 基线（改前） | `:app:testDebugUnitTest --rerun-tasks` | **962 / 0 / 3** |
| Android 本分支（合并 main 前） | 同上 | **971 / 0 / 3**（基线 962，+9） |
| Android 合并 main 后 | 同上 | **982 / 0 / 3**（main 新增 11 条，全绿） |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **83/83 passed**，95.60 s |
| MSVC 构建 | `CMAKE_BUILD_PARALLEL_LEVEL=1 NYCDESK_WIN_MEDIA_BUILD_DIR=D:/CapyData/build/nycd160 bash tools/build/build_win_media.sh` | **零告警**（`/W4 /WX`），产出 host/client/ffi |
| MSVC ctest | `ctest --test-dir D:/CapyData/build/nycd160 -E local_input` | **31/31 passed**，101.73 s |
| Flutter analyze | `flutter analyze` | **No issues found!** |
| Flutter test | `flutter test -j 1` | **634 通过 / 2 跳过**（-j 1） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| dup | 同上 | ratio **0.014587**、cap **19290**、**headroom 532**、`input_digest=1a69fe0162e6`、ratchet ok（合并 main 后已 `--update-baseline`） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议生成物 | `python protocol/codegen/gen.py --check` | 12 文件一致（schema_rev=25，本轮未改 schema） |

### §5 端到端证据（宿主 `--serve`，两段独立会话）

命令要点：`nycdesk_host.exe --profile test --serve --listen 127.0.0.1:39161 --print-port --echo-only
--echo-input --require-code ABCD2345`，客户端跑两次 `nycdesk_client.exe … --count 1`。

```
port=39161
link_armed direct=1 relay=0
lan_addr=192.168.110.228:39161
lan_addr=172.22.176.1:39161
session_tls=on spki_pin=5d9b71ca972d…
auth mode=srp
--- 第一段 ---
srp_ok method=srp6a group=rfc5054-2048 role=host peer=nycdesk-client
serve_session_end index=1 status=Ok
session.done 计数 = 1
--- 第二段（同一端口、同一自设码）---
client2_exit=0
serve_session_end index=1 status=Ok
serve_session_end index=2 status=Ok
session.done 计数 = 2
```
证明三件事：断开真的释放会话（`session.done`）、端口与宿主进程复用（`--serve`）、重连不需要换码。
**没有碰任何手机**；第二条主控端的「被占」文案是代码 + 单测证明的 UI 路径，未在真机重放。

### §6 真机三步（用户照做；本线程 DEFERRED）

1. PC 启动被控端（桌面 App「允许被控」或 CLI），日志抄下 `lan_addr=<IP>:<端口>`、
   `session_tls=on spki_pin=…`、配对码。手机与 PC 同一 WiFi。
2. 手机服务器仍填**信令服务器**，输入 `配对码@信令服务器:端口`。预期：连接页依次显示
   「连接信令服务器 → 核实配对码 → 判定直连是否可达 → 建立会话通道」；进会话后信息面板
   `链路：TLSv1.3 · 直连（不经服务器） · pin 已校验`；`logcat` 有
   `candidate plan=Direct addr=<PC IP>:<端口>` 与 `path plan path=direct … fallback=…`。
3. 断开（更多 → 断开连接）：手机回连接页；PC 日志出现 `session.done` 与 `serve_session_end`。
   同 WiFi 重连：仍直连、仍用原码。切移动网络再连：要么中继，要么得到
   「被控端只公布了局域网地址…」/「中继没有应答」的明确原因，不允许只给英文底层异常。

### §7 未做 / 边界

- **无信令直连（手机直接填被控端 IP）没有实现**。它是新功能：需要一个模式开关、被控端地址来源
  （现在有了 `lan_addr`）、会话 pin/TOFU 的取舍（空 pin + SRP 可连但不钉身份）。NYCD-81 的估算
  是 2–3 人日；建议单开线程，不在「收尾」里夹带。
- 首帧占位文案仍是 `PARTIAL：等待远端 H.264 画面`（开发者口径）。属风格问题，本轮不改。
- 未在真机上点过任何一步（CREW 2026-12-04：默认不碰手机），真机项均为 `DEFERRED`。

## PR

无。按任务书不 push、不开 PR。合并命令：`git merge --no-ff 28a67eae`（基线 `2b970962`）。

## Needs

1. **Captain 决定合并**（本地 main）。合并后建议用户按 §6 在真机上点一遍。
2. **是否单开线程做「无信令直连」**：本轮只补齐了现有链路的界面与可观测性，没有新增传输模式。
3. `dup` 基线已刷新（headroom 437，绿色）；下一批开工前不需要先抽公共段。

## Cost

一条设备线程；Android 全量 `--rerun-tasks` ×2（基线 + 改后）+ 单类 ×2、MinGW 构建+ctest、
MSVC 构建+ctest、Flutter analyze+全量 test（-j 1）、门禁 ×3、selftest ×1、gen ×1、
宿主 e2e ×2 轮。未改 `D:\MyProg\NYCDesk`，未碰手机。

## Lesson

1. **「链路通了」不等于「界面把话说清了」。** 直连/回落/首帧的判据都在，但用户在按下连接
   到画面出现之间读不到任何一级；失败时拿到的是英文原文。收尾工作的价值在把内部事实翻成
   「卡在哪 + 下一步做什么」，而不是再加一条传输路径。
2. **给用户抄的地址必须由产品打印，不能让他去 ipconfig。** 宿主有了 `lan_addr`、桌面被控页
   有了「本机地址」，才算「从输入地址」这一段闭环。
3. **无信令直连是边界，不是 bug。** 输入框的 host:port 一直是信令服务器；把失败提示写清
   （「这里要填信令服务器地址，不是被控端 IP」）比偷偷改语义安全。新功能另开线程。
