# NYCD-145 中继端到端：蜂窝网络下能连回家里的被控端

分支 `feat/NYCD-145-relay-e2e`，**已 rebase 到 `fc8b204a`**（含 NYCD-143 / 144 / 146）。
**生产环境已部署并通过冒烟**（2026-12-05，Captain 执行；我未登录生产）。部署过程中暴露了本文档
一处错误：`--relay-addr/--relay-port` 是**下发给会话两端的地址**、不是中继的绑定地址——见 §5。
本文所有结论都附命令或日志原文；做不到的写「未验证 + 原因」。

## 0. 一句话结论

蜂窝网络下的主控端现在**先判这批候选有没有值得拨的，再决定走直连还是中继**；被控端**同时**
监听本地端口并接受信令推来的中继票，两条通道谁先来就接谁。线上 8443 入口从「只有二进制、
没有源码」变成仓库里可重建的 `server/ingress`（Go，`cmd/muxd`），首字节（`0x16` vs 其它）
先于 TLS 解析分流，每条连接打一行 `route=signaling|tunnel|relay`。信令侧的 `--relay-*` 不再
靠手改线上单元：`install-signaling.sh --relay-addr/--relay-port` 直接渲染（§5）。

自测：本机 e2e 四场景全过（真 Go 信令 + 真 Go 中继 + 真 Go 入口 + 真宿主/客户端进程）；
MSVC `/W4 /WX` 零告警；MinGW ctest 72/72；十道门禁 10/10；`gen.py --check` 12 文件 up to date。
**生产服务器上的部署我没做也没跑**——按任务书，部署由 Captain 执行。

## 1. 根因（为什么会发生，为什么以前的修法没碰到）

三条独立的缺陷叠在一起，缺一条都还能"看起来能用"：

### 1.1 主控端：候选不可达时先死拨，误判成"网络差"

主控端拿到信令 lookup 回的候选（`host:port`）就**无条件直连**，一个 6 秒拨号超时 + 一轮重试 =
**18.3s** 才轮到中继（红证据见 §4.1）。而"候选是不是在我这个网段里"这件事，本机**不需要
对端配合就能回答**：UDP `connect()` 只查本机路由表，不发包，`getsockname()` 就给出"要出公网
会走哪张网卡"。这个探测宿主侧早就有（`native/host/main.cpp` 里那份 40 行 OS 调用），而主控端
没有——**同一个问题两处各写一份，只有一处写了**。

第一版判据是自写的 `/24` 比较（`ChooseDirectAttempt(candidate, port, RouteProbe)`）。与
NYCD-146 合流后发现 146 的 `net/candidate_race.hpp` 已经有同一件事的更强判据
（`AssessCandidate`：同网段 / 公网 / 中继 / 拨了也白拨，前缀感知、含 CGNAT 与链路本地），
于是**删掉自己那份**（`common/ipv4.hpp`、`platform/udp_route_probe.hpp` 一并删），只留一层
列表级的策略（§1.5）。

### 1.2 被控端：中继是"模式"，不是通道

宿主原来是 `--serve`（直连）与 `--via-relay`（等中继票）**互斥**：一次只能武装一条路。
后果是用户换个网络就得换启动参数（而且他不看日志就不知道要换），桌面壳也没法自动切换。
真并发两个观众需要 per-viewer 媒体管线，属另一项架构改动，**本轮不做**（见 §6）；本轮做的是
「双路武装、一次一条会话、串行」。

### 1.3 线上 8443 入口：只有二进制，没有源码

线上入口（分流信令 / 隧道 / 中继）此前是一个**仓库里没有源码**的旧 `muxd`，中继没有入口可用
（中继自己只监听回环）。这带来一个更糟的副作用：**线上跑的东西无法复现**，中继链路的任何
问题都只能在生产上猜。本轮把它做成 `server/ingress`（参数与线上一致，加 `-relay`），
`docs/ingress.md` §5 如实写了「与旧二进制除三路分流外的其它行为未验证」。

### 1.4 为什么以前没发现

- 之前的验收都在**同一网段**里跑（候选 `127.0.0.1` / 局域网地址），直连总是立刻成功，
  「候选不可达」这条路从来没被走过；
- 旧验收用**中继私有的端到端脚本**，没有"同一宿主同时接中继与直连"的场景，
  所以"两条路互斥"这件事不可见；
- 宿主侧那份 UDP 探测是**只用来看日志**的（拿不到 LAN IP 就退回空列表），从没参与过决策，
  于是它的判据也没被当成"可达性判据"看待过。

### 1.5 与 NYCD-146 的分工（合流后的最终形态）

两层，职责不重叠：

1. **可达性（决定性）** —— `session/candidate_reach.hpp`：`DialableCandidateCount` /
   `ChooseDirectAttempt`。一条值得拨的都没有 → **一次都不拨**，直接申请中继。
2. **竞速（优化）** —— `net::RaceCandidates`（146）：并行拨多条，同网段优先、公网/中继
   错开 300ms，先连上的赢。

混在一起会让"全都不可达"表现为一次注定失败的竞速，日志里看不出真正原因。

## 2. 改动清单

新增：

| 路径 | 作用 |
|---|---|
| `server/ingress/` | Go 模块 `nycdesk/ingress`。`cmd/muxd/main.go`、`internal/muxd/route.go`（首字节 + SNI 分流）、`internal/muxd/server.go`（监听/转发/splice）、`internal/muxdcmd/muxdcmd.go`（flag + 停机审计）、`nycdesk-muxd.service`、`README.md` |
| `docs/ingress.md` | §3 部署（含 §3.5 信令打开中继的新写法）+ §4 回滚 + §5 未验证边界 |
| `tools/test/e2e/relay-dual-e2e.sh` | 四场景端到端（真进程），支持 `--host-bin/--client-bin` |
| `native/common/include/nycdesk/session/candidate_reach.hpp` | 列表级判定（建在 146 的 `AssessCandidate` 上，30 行） |
| `tests/native/candidate_reach_test.cpp` | 该判定的单测（7 个用例，已注册进 `native/CMakeLists.txt` 源清单与 ctest 套件表） |
| `tests/support/candidate_race_fixture.hpp` | 把 146 测试里的 `MakeCandidate`/`ScriptedDialer` 抽出来共用（避免第二份夹具） |

修改：

| 文件 | 改了什么 |
|---|---|
| `native/common/include/nycdesk/session/host_runner.hpp` | 删 `transport::RelayEndpoint relay` 与 `bool* link_lost`；加 `using RelayGrantSource = std::function<Status(transport::RelayEndpoint*)> relay_grant;`（**接口变化在此点名**） |
| `native/common/src/session/host_runner.cpp` | `AcquireSessionSocket` 双路武装；新增 `LinkKind`/`LinkKindName`；日志 `link_armed direct=1 relay=N`、`session_link=direct\|relay`；事件加 `link` 字段 |
| `native/host/main.cpp` | 删除模式互斥；`relay_grant` 回调用 `WaitRelayGrant(&grant, 1)` 非阻塞取票；`--via-relay` 收下不改变行为，`--relay-reauth/--relay-sessions/--relay-wait-ms` 显式拒绝 exit 2；会话循环统一到 `--serve` |
| `native/client/main.cpp` | lookup 后先算 `transport_choice`（列表级），值得拨才进 146 竞速；`relay_unavailable … fallback=direct`；直连失败 `transport_fallback=relay`；`--via-relay` 仍是强制 |
| `tests/native/candidate_race_test.cpp` | 改用共用夹具（断言一处未改） |
| `server/signaling/internal/app/launch.go` | `--relay-ttl` 为 0 时落成 `relaytoken.DefaultTTL`（原来 0 会真的写进票里） |
| `server/signaling/internal/app/launch_internal_test.go` | `TestRelayOptionsResolvesEffectiveTTL` |
| `server/relay/nycdesk-relay.service` | `-listen 127.0.0.1:9444`（只回环，公网只留 8443） |
| `tools/deploy/aws-ubuntu22/install-signaling.sh` | 新增 `--relay-addr/--relay-port/--relay-secret-env/--relay-secret-file`：渲染 `EnvironmentFile` + `-relay-*` 到信令单元；不带时单元逐字节不变；只给一半或密钥缺失直接 FAIL |
| `tools/deploy/aws-ubuntu22/build-deploy.sh` | `build_one` 参数化为 `<arch> <模块目录> <cmd> <out>`，产出 `muxd-linux-*` 与 `nycdesk-relay-linux-*`，装两份 unit |
| `server/relay/README.md`、`docs/relay.md` | 运行口径改成"中继不是模式"；§4.1 改成两层判定（可达性 × 竞速） |

**我自己做的设计决定**（没向 Captain 请示，如实列出，可以推翻）：

1. 宿主「双路武装、一次一条会话」（串行）。真并发要 per-viewer 媒体管线，属架构改动。
2. 传输标签用新字段 `session_link=direct|relay`，**不复用**已有 `transport=tls|tcp`
   （那个字段说的是"会话下层的承载"，改它的语义会污染历史日志的解读）。
3. 候选判定按「列表级可达性 → 竞速」两层，而不是把可达性塞进竞速内部。

## 3. 入口怎么分流（可复核的部分）

`server/ingress/internal/muxd/route.go` `ChooseByFirstByte`：首字节不是 `0x16`
（TLS handshake record）就**一定是中继前导**——中继前导是明文的 `NYCDESK-RELAY/1 viewer …`，
与 TLS 的首字节天然不相交，所以这个判定**不需要解析 TLS**，也就不会被畸形 ClientHello 影响。
首字节是 `0x16` 时才继续读 ClientHello 取 SNI，SNI 前缀匹配 → 隧道，否则 → 信令
（解析失败一律给信令，让后端的 TLS 栈给出准确错误）。判定时已经读走的字节放在 `Decision.Head`
里，splice 前**原样写回后端**——漏掉这一步的失败在下游看起来像"协议不对"，所以有用例钉住。

## 4. 证据

### 4.1 红：动手之前先证明"现在不行"

基线二进制（`main` 的宿主/客户端，`D:\CapyData\build\nycd145\baseline\`），真信令 + 真中继 + 真入口：

**被控端** —— 宿主 `--serve` + 中继票，中继会话建不起来：

```
relay_reauth=failed attempts=1 elapsed_ms=7048 budget_ms=30000 reason=pair_timeout
FAIL: 中继会话没建立（…/client-relay.log 里找不到 'srp_ok method=.*role=client'）
```

**主控端** —— 候选 `192.168.250.250`（到不了的私网地址）：

```
  候选不可达时的这一轮耗时 18322ms
FAIL: 客户端没有判定为「先申请中继」（…/client-auto.log 里找不到 'transport_choice=relay'）
```

### 4.2 变异红：每条新断言都红过一次（rebase 后重做）

| 变异 | 红 |
|---|---|
| `candidate_reach.hpp`：把 `kUnusable` 也算成"值得拨" | `CHECK 失败: DialableCandidateCount(candidates, LocalCellular()) == 0u`、`ChooseDirectAttempt(...) == kPreferRelay`、`== 1u`；**用例 7 个，失败 2 个，断言失败 3 处** |
| `candidate_reach_test.cpp`：把"全不可达"那张表改用 home 网段 | `CHECK 失败: dialer.calls() == 0`（证明"一次都不拨"不是空断言） |
| `route.go`：首字节判定加一条"先解析 TLS"的旁路 | `--- FAIL: TestChooseByFirstByte`、`TestSniffRoutesRealConnections`、`TestServerRoutesToThreeBackends`、`TestServerRejectsRelayWhenUnconfigured` |
| `launch.go`：`--relay-ttl` 为 0 时不落默认值 | `--- FAIL: TestRelayOptionsResolvesEffectiveTTL`，`未给 --relay-ttl 时应落成默认 1m0s，实际 0s` |

改完后逐条还原（`git checkout <file>`），再跑一遍确认绿。

### 4.3 绿：最终二进制上的端到端（四场景）

命令（二进制 sha256 前 8 字节：host `d24e5934` / client `da8c8181`，构建于本节所述代码树）：

```bash
NYCDESK_HOST_BIN=/d/CapyData/build/nycd145/win_media/nycdesk_host.exe \
NYCDESK_CLIENT_BIN=/d/CapyData/build/nycd145/win_media/nycdesk_client.exe \
NYCDESK_E2E_WORK_DIR=/d/CapyData/build/nycd145/e2e-final2 \
bash tools/test/e2e/relay-dual-e2e.sh
```

输出：

```
== 场景 1：同一宿主同时服务 中继会话 与 局域网直连会话 ==
  - 两条会话都通过：2 条会话，transport = session_link=relay session_link=direct
== 场景 2：候选是到不了的私网地址 → 主控端自动改走中继 ==
    候选不可达时的这一轮耗时 1260ms
  - 自动中继：1260ms 内建立会话
== 场景 3：服务器没有中继时的降级（两半都要验） ==
  - relay=off：远网显式回落直连（失败），同网段照旧直连成功
== 场景 4：入口的首字节分流真的把明文前导送去了中继 ==
    入口回应：ERR bad_token
relay-dual-e2e: PASS（4 个场景全部通过）
```

四个场景各自在验什么（不重复验同一件事）：

1. **一台宿主同时服务两条通道**：中继会话与直连会话在同一个宿主进程里先后跑通；
2. **自动判定**：候选不可达时 1260ms 内改走中继（红线 18322ms），日志里有 `transport_choice=relay`；
3. **降级两半**：服务器没有中继时，远网显式回落直连并**失败**（不是静默成功），
   同网段照旧直连成功——「没有坏东西」必须配「好东西存在」；
4. **入口分流**：往入口灌一条假票的中继前导，中继在入口后面回 `ERR bad_token`；
   回 0 字节就说明分流没生效（还在旧二进制上）。

### 4.4 三端编译与测试（rebase 后的树）

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` | `NYCDESK_WIN_MEDIA_BUILD_DIR='D:\CapyData\build\nycd145\win_media' bash tools/build/build_win_media.sh` | **PASS，告警行数 0** |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **72/72**（`local_input` 按设计 skip：会往真实桌面注入） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | **12 file(s) up to date (schema_rev=22, messages=49, errors=31)** |
| 门禁 | `python tools/ci/runall.py` | **10/10**（dup 数字见 §4.5） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| 信令（Go） | `go vet ./... && go test -p 2 ./... -count=1` | vet OK；**全包 ok**（`test/qa 25.3s`、`test/e2e 4.9s`） |
| 信令（`-race`） | `go test -p 1 -race ./... -count=1` | **全包 ok**（`test/qa 27.8s`） |
| 入口（Go） | `go vet ./... && go test -p 1 -race ./... -count=1` | vet OK；`ok nycdesk/ingress/internal/muxd` |
| Linux（WSL g++ 11.4） | `cmake --preset common-gcc-debug && cmake --build … --target nycdesk_common` | `lib=0`，0 error（`-Wall -Wextra -Wpedantic -Werror`） |

关于 ctest 的 72：`main`（`fc8b204a`）是 **71**，本分支只新增 **1** 个套件
（`candidate_reach`）→ 72。146 的 `candidate_race` / `port_map` 已经在 main 的 71 里。

**Go 测试必须限并发（这台机器上的实测结论）**：`go test ./...` 默认按 CPU 数并发编译，
会随机炸成 `go: error obtaining buildID for go tool compile: exit status 0xc0000142`
（DLL 初始化失败）或 `runtime.mgc` 里的 fatal，表现是十几个包 `[build failed]`——**不是用例失败**；
`-p 2` / `-p 1` 下同一份代码全绿。`test/qa` 偶发的 `fork/exec … Insufficient system resources`
同根因。**没有为了变绿改用例或超时。**

### 4.5 十道门禁（10/10，dup 是黄区，如实报）

```
PASS dup [yellow] ratio=0.014866 files=756 tokens=16700/1123361 cap=16850 headroom=150 blocks=10
PASS boundary files=153 violations=0
PASS common_sync common=67 win=66 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=22
PASS scancode 102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 20 常量 + 97 字符
PASS secret files=834 leaks=0
PASS trustpin files=468 violations=0
PASS authgate files=940 declarations=40 allowlisted=40 unlisted=0 stale=0 evidence=16/16
PASS metrics reuse=0.6934 (min 0.6)
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
```

**dup 三数 + digest 一起报**：dup **16700** / cap 16850 / headroom **+150** / `input_digest`
**cd30669f613c** → **yellow（headroom < 200）但 PASS**。参照：`fc8b204a` 本身是 16698 / **+43**
（也在黄区，digest 不同，不作同一样本比较）。也就是说本批净贡献是 **+107**，不是把门禁搞黄的
那一方；但下一批开工前仍要先抽公共段。

一度是 **FAIL**（headroom −5）：与 main 合流后新增了两处重复，已按"抽公共段"处理掉：
`muxdcmd.go ↔ relaycmd.go` 的 77-token Go 入口骨架（改成入口自己的停机审计形状：`signal.Notify`
+ 显式 `muxd_signal` 日志行 + 取消，而不是照抄 `signal.NotifyContext` 三行）；
`client/main.cpp ↔ client_runner.cpp` 的 68-token 注释块（随候选逻辑重写消失）。
棘轮基线按规矩刷新（`dupcheck.py --update-baseline`），`rules.lock.json` 由
`rules_guard.py --update-lock --why "…rebase 到 fc8b204a…"` 重签，**阈值一个都没动**。

## 5. 部署（由 Captain 执行；我只交步骤）

三件套都在仓库里，不需要手改线上文件：

1. **入口**：`server/ingress/nycdesk-muxd.service`（`-listen 0.0.0.0:8443`、`-relay 127.0.0.1:9444`）
   + `docs/ingress.md` §3.1~3.3（编 `muxd-linux-amd64` → 对 sha → 装单元 → `muxd_ready`）。
2. **中继**：`server/relay/nycdesk-relay.service`（`-listen 127.0.0.1:9444`、
   `LoadCredential=relay.secret:/etc/nycdesk/relay.secret`）+ `docs/ingress.md` §3.4。
3. **信令**：`install-signaling.sh --relay-addr <公网入口> --relay-port 8443`，脚本渲染
   `EnvironmentFile=-/opt/nycdesk/signaling/relay.env`（0640 root:nycdesk，内容是 `NAME=<64 hex>`）
   与 `-relay-addr/-relay-port/-relay-secret-env`；不带 `--relay-*` 时单元逐字节不变（升级脚本
   不会被动打开中继）；只给一半或密钥文件缺失 → FAIL 退出 2。见 `docs/ingress.md` §3.5。

**两个地址别混（2026-12-05 生产部署踩到，是我的文档写错）**：`--relay-addr/--relay-port` 是
**下发地址**——信令把它发给会话两端去拨；relay 的 `-listen` 才是**绑定地址**。经 8443 入口部署时
绑定是 `127.0.0.1:9444`、下发是**公网入口**`<公网IP>:8443`（前导首字节 `'N'` 由入口分流到 9444）。
写成同一个回环时，客户端会去拨自己的回环，现场红字 `relay_dial=failed phase=tcp
peer=127.0.0.1:9444` + `中继建链失败（Timeout）`。为此加了启动期护栏：下发地址是回环时信令多打
一行 `relay_advertise_loopback …`（不阻断启动，同机联调时回环是对的），单测
`TestRelayAdvertiseLoopbackWarns` 钉住"回环必报、公网不报"。

两条硬证据：`journalctl -u nycdesk-muxd` 里 `event=muxd_ready … relay=127.0.0.1:9444`；
信令日志 `relay=<公网入口IP>:8443 ttl=1m0s secret_fp=<8 hex>` 与中继日志的 `secret_fp` **相同**
（不同 = 两把密钥 = 客户端拿到票后中继回 `ERR bad_token`）。回滚见 §4（恢复单元备份 + 旧二进制；
中继/信令侧是纯增量，不回滚也不影响原直连链路）。

## 6. 没做到 / 未验证（不许当"通过"）

1. **真蜂窝网络下的真机会话 = DEFERRED**：本机 e2e 用 `192.168.250.250`（不可路由的私网地址）
   模拟"候选不可达"，判据与回落路径是真的，但**没有在手机蜂窝 + 家里被控端**上跑过。
   三步验法：① 家里 `nycdesk_host.exe --via-signaling <公网>:8443 --listen 0.0.0.0:9443 --serve`；
   ② 手机关 WiFi 用蜂窝，主控端 `--via-signaling <公网>:8443 --code <码>`（**不带** `--via-relay`）；
   ③ 期望主控端日志 `transport_choice=relay`（不该出现直连的 18s 等待），宿主 `session_link=relay`。
   （经入口的那一跳已在生产上验通——`session_link=relay`、`relay_prelude=pairing_done`，
   所以这里剩下的只是"手机换到蜂窝网络"这一半。）
2. **宿主并发两个观众 = DEFERRED**（架构改动，见 §2 决定 1）。
3. **Android 主控端 = 归 NYCD-144**，本轮没改 `MainActivity.kt`，也没碰任何手机。
4. **线上旧 `muxd` 的其它行为未验证**（除三路分流；仓库里没有源码可比对，`docs/ingress.md` §5 已写）。
5. **Linux 整包 ctest 未跑通**：`common-gcc-debug` 卡在
   `tests/native/host_parent_gone_test.cpp:27 #include <windows.h>`，main 里也无条件列进
   `native/CMakeLists.txt`——既有问题，不是本轮引入。本轮 Linux 侧验到的是 `nycdesk_common`
   库编译链接通过（覆盖本轮所有 common 改动）。
6. **dup 余量 +150（黄区）**：下一批先抽公共段。没有抬 cap、没有删断言。

## 7. 排障速查

| 现象 | 先看哪一行 |
|---|---|
| 蜂窝下还是等 18s 才连上 | 主控端日志有没有 `transport_choice=`：没有 = 旧二进制；`direct` = 判据认为有候选值得拨（看 `local=` 与本机网段） |
| 中继会话建立后立刻断 | 中继日志 `ERR bad_token` → 两侧 `secret_fp` 不一致（密钥两份） |
| 入口 0 字节回应 | 分流没生效：`nc` 冒烟（§3.6 ①）应回 `ERR bad_token` |
| 宿主只接直连不接中继 | `link_armed direct=1 relay=0` → 信令没给中继参数（`RELAY_REQUIRED`），客户端会打 `relay_unavailable … fallback=direct` |
