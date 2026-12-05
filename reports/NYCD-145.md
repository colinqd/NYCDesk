# NYCD-145 中继端到端：蜂窝网络下能连回家里的被控端

分支 `feat/NYCD-145-relay-e2e`，基线 `main` = `91f6c87e`。**只提交本地，未 push、未开 PR。**
本文所有结论都附命令或日志原文；做不到的写「未验证 + 原因」，不写「通过」。

## 0. 一句话结论

蜂窝网络下的主控端现在**先判候选是否可达，再决定走直连还是中继**；被控端**同时**监听本地端口
并接受信令推来的中继票，两条通道谁先来就接谁。线上 8443 入口从「只有二进制、没有源码」变成
仓库里可重建的 `server/ingress`（Go，`cmd/muxd`），首字节（`0x16` vs 其它）先于 TLS 解析分流，
每条连接打一行 `route=signaling|tunnel|relay`。

自测：本机 e2e 四场景全过（含真 Go 信令 + 真 Go 中继 + 真 Go 入口 + 真宿主/客户端进程）；
MSVC `/W4 /WX` 零告警；MinGW ctest 70/70；十道门禁 10/10；`gen.py --check` 12 文件 up to date。
**生产服务器上的部署我没做也没跑**——按任务书，部署由 Captain 执行；`docs/ingress.md` §3 给了
10 条命令与预期输出，§4 是回滚。

## 1. 根因（为什么会发生，为什么以前的修法没碰到）

三条独立的缺陷叠在一起，缺一条都还能"看起来能用"：

### 1.1 主控端：候选不可达时先死拨，误判成"网络差"

主控端拿到信令 lookup 回的候选（`host:port`）就**无条件直连**，一个 6 秒拨号超时 + 一轮重试 =
**18.3s** 才轮到中继（红证据见 §4.1）。而"候选是不是在我这个网段里"这件事，本机其实**不需要
对端配合就能回答**：UDP `connect()` 只查本机路由表，不发包，`getsockname()` 就给出"要出公网
会走哪张网卡"。这个探测宿主侧早就有（`native/host/main.cpp` 里那份 40 行 OS 调用），而主控端
没有——**同一个问题两处各写一份，只有一处写了**。

判据本身（`candidate_reach.hpp`）是纯函数：`候选 /24 == 本机出接口地址 /24` 才认为可达，
否则 `kPreferRelay`。所以它能在单测里被钉住（§4.3 的变异红就是这么来的）。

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
  于是它的判据（`192.0.2.1` 的 TEST-NET 路由）也没被当成"可达性判据"看待过。

## 2. 改动清单

新增：

| 路径 | 作用 |
|---|---|
| `server/ingress/` | Go 模块 `nycdesk/ingress`。`cmd/muxd/main.go`（15 行）、`internal/muxd/route.go`（267 行，首字节 + SNI 分流）、`internal/muxd/server.go`（181 行，监听/转发/splice）、`internal/muxdcmd/muxdcmd.go`（79 行，flag）、`nycdesk-muxd.service`、`README.md` |
| `docs/ingress.md` | §3 部署 10 条命令 + §4 回滚 + §5 未验证边界 |
| `tools/test/e2e/relay-dual-e2e.sh` | 四场景端到端（真进程），支持 `--host-bin/--client-bin` |
| `native/common/include/nycdesk/common/ipv4.hpp` | 全仓唯一的 `ParseIPv4`（`native/host/lan_address.hpp` 改为 include 它） |
| `native/common/include/nycdesk/platform/udp_route_probe.hpp` | 全仓唯一的 UDP 路由探测（宿主与主控端共用） |
| `native/common/include/nycdesk/session/candidate_reach.hpp` | 候选可达性判据（纯函数） |
| `tests/native/candidate_reach_test.cpp` | 该判据的单测（已注册进 `native/CMakeLists.txt` 源清单与 ctest 套件表） |

修改：

| 文件 | 改了什么 |
|---|---|
| `native/common/include/nycdesk/session/host_runner.hpp` | 删 `transport::RelayEndpoint relay` 与 `bool* link_lost`；加 `using RelayGrantSource = std::function<Status(transport::RelayEndpoint*)> relay_grant;`（**接口变化在此点名**） |
| `native/common/src/session/host_runner.cpp` | `AcquireSessionSocket` 双路武装；新增 `LinkKind`/`LinkKindName`；日志 `link_armed direct=1 relay=N`、`session_link=direct\|relay`；事件加 `link` 字段 |
| `native/host/main.cpp` | 删除模式互斥；`relay_grant` 回调用 `WaitRelayGrant(&grant, 1)` 非阻塞取票；`--via-relay` 收下不改变行为，`--relay-reauth/--relay-sessions/--relay-wait-ms` 显式拒绝 exit 2；会话循环统一到 `--serve`；`ProbeLocalIPv4` 改用 common 的探测 |
| `native/client/main.cpp` | `ProbeRouteFor` + lookup 后 `transport_choice=` 判定；`relay_unavailable … fallback=direct`；直连失败打 `transport_fallback=relay`；`--via-relay` 仍是"强制走中继" |
| `server/signaling/internal/app/launch.go` | `--relay-ttl` 为 0 时落成 `relaytoken.DefaultTTL`（原来 0 会真的写进票里） |
| `server/signaling/internal/app/launch_internal_test.go` | `TestRelayOptionsResolvesEffectiveTTL` |
| `server/relay/nycdesk-relay.service` | `-listen 127.0.0.1:9444`（只回环，公网只留 8443） |
| `tools/deploy/aws-ubuntu22/build-deploy.sh` | `build_one` 参数化为 `<arch> <模块目录> <cmd> <out>`，产出 `muxd-linux-*` 与 `nycdesk-relay-linux-*`，装两份 unit |
| `server/relay/README.md`、`docs/relay.md` | 运行口径改成"中继不是模式"（宿主 `--serve` 会话循环），补 §4.1 自动判定、§5 日志字段、§6 DEFERRED、§7 排障 |

**我自己做的设计决定**（没向你请示，如实列出，可以推翻）：

1. 宿主「双路武装、一次一条会话」（串行）。理由：真并发要 per-viewer 媒体管线，属架构改动；
   串行能让"同一宿主既接中继又接直连"这条验收成立，代价是第二个观众排队。
2. 传输标签用新字段 `session_link=direct|relay`，**不复用**已有 `transport=tls|tcp`
   （那个字段说的是"会话下层的承载"，改它的语义会污染历史日志的解读）。
3. 候选可达性按 `/24` 判定，配两级回落：`relay_unavailable`（拿不到中继授权 → 回落直连，
   并明说 `fallback=direct`）与 `transport_fallback=relay`（直连失败 → 改走中继）。

## 3. 入口怎么分流（可复核的部分）

`server/ingress/internal/muxd/route.go:59` `ChooseByFirstByte`：首字节不是 `0x16`
（TLS handshake record）就**一定是中继前导**——中继前导是明文的 `NYCDESK-RELAY/1 viewer …`，
与 TLS 的首字节天然不相交，所以这个判定**不需要解析 TLS**，也就不会被畸形 ClientHello 影响。
首字节是 `0x16` 时才继续读 ClientHello 取 SNI（`route.go:92`），SNI 前缀匹配 → 隧道，
否则 → 信令（`route.go:74`；解析失败一律给信令，让后端的 TLS 栈给出准确错误）。
判定时已经读走的字节放在 `Decision.Head` 里，splice 前**原样写回后端**（`server.go:147`）——
漏掉这一步的失败在下游看起来像"协议不对"，所以有专门的用例钉住（§4.2 的 `TestServerRoutesToThreeBackends`）。

## 4. 证据

### 4.1 红：动手之前先证明"现在不行"

基线二进制（`main` 的宿主/客户端，`D:\CapyData\build\nycd145\baseline\`），真信令 + 真中继 + 真入口：

**被控端（`red-baseline.txt`）** —— 宿主 `--serve` + 中继票，中继会话建不起来：

```
relay_reauth=failed attempts=1 elapsed_ms=7048 budget_ms=30000 reason=pair_timeout
FAIL: 中继会话没建立（…/client-relay.log 里找不到 'srp_ok method=.*role=client'）
```

**主控端（`red-client.txt`）** —— 候选 `192.168.250.250`（到不了的私网地址）：

```
  候选不可达时的这一轮耗时 18322ms
FAIL: 客户端没有判定为「先申请中继」（…/client-auto.log 里找不到 'transport_choice=relay'）
```

### 4.2 变异红：每条新断言都红过一次

「跑通过」不算证据，得先证明这个检查**会红**。逐个把实现改坏、跑、观察红、还原：

| 变异 | 红 |
|---|---|
| `ChooseByFirstByte` 改成先看 SNI（即"先解析 TLS再分流"） | `--- FAIL: TestChooseByFirstByte`（`mutation-red.txt`） |
| 分流后不把 `Head` 写回后端 | `--- FAIL: TestServerRoutesToThreeBackends`，`中继前导没有原样到达后端："relay\nping\n"`（`mutation-red2.txt`） |
| `candidate_reach.hpp` 的 `/24` 判据改成"永远直连" | `CHECK 失败: choice == DirectChoice::kPreferRelay` 等 3 处（`mutation-red3.txt`） |
| `--relay-ttl` 为 0 时不落默认值 | `--- FAIL: TestRelayOptionsResolvesEffectiveTTL`，`未给 --relay-ttl 时应落成默认 1m0s，实际 0s`（`mutation-red4.txt`） |

### 4.3 绿：最终二进制上的端到端（四场景）

命令（二进制的 sha256 前 8 字节：host `d24e5934` / client `da8c8181`，构建于提交 `2a5a31c1`）：

```bash
NYCDESK_HOST_BIN=/d/CapyData/build/nycd145/win_media/nycdesk_host.exe \
NYCDESK_CLIENT_BIN=/d/CapyData/build/nycd145/win_media/nycdesk_client.exe \
NYCDESK_E2E_WORK_DIR=/d/CapyData/build/nycd145/e2e-final \
bash tools/test/e2e/relay-dual-e2e.sh
```

输出（`e2e-final`，2026-12-05）：

```
== 场景 1：同一宿主同时服务 中继会话 与 局域网直连会话 ==
    1a 中继会话  1b 直连会话（同一宿主进程）
  - 两条会话都通过：2 条会话，transport = session_link=relay session_link=direct
== 场景 2：候选是到不了的私网地址 → 主控端自动改走中继 ==
    候选不可达时的这一轮耗时 1283ms
  - 自动中继：1283ms 内建立会话
== 场景 3：服务器没有中继时的降级（两半都要验） ==
  - relay=off：远网显式回落直连（失败），同网段照旧直连成功
== 场景 4：入口的首字节分流真的把明文前导送去了中继 ==
    入口回应：ERR bad_token
relay-dual-e2e: PASS（4 个场景全部通过）
```

四个场景各自在验什么（不重复验同一件事）：

1. **一台宿主同时服务两条通道**：中继会话与直连会话在同一个宿主进程里先后跑通，
   证明"双路武装"真的成立（红证据 §4.1 是同一个场景反向失败）；
2. **自动判定**：候选不可达时 1283ms 内改走中继（红线 18322ms），日志里有 `transport_choice=relay`；
3. **降级两半**：服务器没有中继时，远网显式回落直连并**失败**（不是静默成功），
   同网段照旧直连成功——「没有坏东西」必须配「好东西存在」（CREW 规则）；
4. **入口分流**：往入口灌一条假票的中继前导，中继在入口后面回 `ERR bad_token`；
   回 0 字节就说明分流没生效（还在旧二进制上）。

### 4.4 三端编译与测试（本轮最终树 `2a5a31c1`）

| 项 | 命令 | 结果 |
|---|---|---|
| MSVC `/W4 /WX` | `NYCDESK_WIN_MEDIA_BUILD_DIR='D:\CapyData\build\nycd145\win_media' bash tools/build/build_win_media.sh` | **PASS，告警行数 0** |
| MinGW ctest | `ctest --test-dir build/ci/common-mingw-debug -E local_input` | **70/70**（`local_input` 按设计 skip：会往真实桌面注入） |
| 协议生成物 | `python protocol/codegen/gen.py --check` | **12 file(s) up to date (schema_rev=22, messages=49, errors=31)** |
| 门禁 | `python tools/ci/runall.py` | 见 §4.5 |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44** |
| 信令（Go） | `cd server/signaling && go vet ./... && go test -p 2 ./... -count=1` | vet OK；**全包 ok**（见下） |
| 入口（Go） | `cd server/ingress && go vet ./... && go test ./... -count=1` | vet OK，`ok nycdesk/ingress/internal/muxd` |
| Linux（WSL g++ 11.4） | `cmake --preset common-gcc-debug && cmake --build … --target nycdesk_common` | `lib=0`，0 error（`-Wall -Wextra -Wpedantic -Werror`） |
| Linux 新测试 TU | `g++ -std=c++17 -Werror … -c tests/native/candidate_reach_test.cpp` | 编译通过 |

**Go 测试必须限并发（这台机器上的实测结论，写下来免得下一个人重新踩）**：
`go test ./... -count=1` 默认按 CPU 数并发编译，在这台机器上会随机炸成
`go: error obtaining buildID for go tool compile: exit status 0xc0000142`（DLL 初始化失败）
或 `runtime.mgc` 里的 fatal，表现是十几个包 `[build failed]`——**不是用例失败**。
`-p 2` 下同一份代码全绿：

```
ok  nycdesk/signaling/cmd/signtool 0.980s      ok  nycdesk/signaling/internal/secure 11.290s
ok  nycdesk/signaling/internal/app 1.858s      ok  nycdesk/signaling/internal/secure/devcert 1.081s
ok  nycdesk/signaling/internal/endpointconfig  ok  nycdesk/signaling/internal/wire 1.612s
ok  nycdesk/signaling/internal/identity        ok  nycdesk/signaling/test/e2e 9.840s
ok  nycdesk/signaling/internal/manifesttrust   ok  nycdesk/signaling/test/qa 31.622s
ok  nycdesk/signaling/internal/pinmanifest     ok  nycdesk/signaling/internal/registry 1.757s
ok  nycdesk/signaling/internal/relay 2.162s    ok  nycdesk/signaling/internal/relaytoken 0.874s
```

`test/qa` 之前那次 `fork/exec … Insufficient system resources` 也是同一个根因（并发 + 资源），
单跑 3 次里 2 次 `ok ~29s`、1 次失败；`-p 2` 下稳定 ok。**没有为了变绿改任何用例或超时。**

### 4.5 十道门禁（终树 10/10 PASS，dup 数字带 digest）

`python tools/ci/runall.py` 在终树上重跑，10 道全 PASS：

```
PASS dup ratio=0.014783 threshold=0.03 files=743 tokens=16149/1092404 cap=16386 headroom=237 blocks=10
PASS boundary files=153 violations=0
PASS common_sync common=66 win=65 excluded=4 missing=0 stale=0
PASS contract checks=29 files=11 schema_rev=22
PASS scancode 102 条共用期望 × dart 101 / vk 90 / evdev 91 / kotlin 20 常量 + 97 字符
PASS secret files=819 leaks=0
PASS trustpin files=460 violations=0
PASS authgate files=925 declarations=40 allowlisted=40 unlisted=0 stale=0 evidence=16/16
PASS metrics reuse=0.6915 (min 0.6) dup=0.014783 platform_loc=30549
PASS rules_guard files=2 keys=50 changed=0 added=0 removed=0
```

**dup 三数 + digest 一起报**：dup **16149** / cap 16386 / headroom **+237** / `input_digest`
**f64b71b258ef**（余量 ≥ 200，不是黄区）。对照：基线 `main` 实测 16224 / +125（本身已在黄区
边缘，digest 不同，不作同一样本比较）。本批新增 700+ 行 Go 与 332 行 e2e 脚本，余量反而从
+125 回升到 +237，靠的是抽公共段而不是抬 cap：`ParseIPv4`（`common/ipv4.hpp`，宿主与主控端
共用）、UDP 路由探测（`platform/udp_route_probe.hpp`，宿主原来的 40 行 OS 调用删掉）、
`muxdcmd.go` 的 rawFlags 形式（把三组重复的 `flag.XxxVar` 调用塌成一张表）。

因此 `dupcheck.py --update-baseline` 刷新了棘轮基线（`tools/ci/dup_baseline.json`：
15973/+298 → 16149/+237，digest `f64b71b258ef`），并按 rules_guard 的锁机制重签
`tools/ci/rules.lock.json`（why 记在重签命令里）。**没有改任何阈值**：`ratio_max`、cap 公式、
`YELLOW_HEADROOM` 全部原样。

## 5. 部署（由 Captain 执行；我只交步骤）

`docs/ingress.md` §3 = 10 条命令，顺序是：打包机编 `muxd` → 传包对 sha → 装单元 → 中继密钥与
单元（`-listen 127.0.0.1:9444`）→ 信令打开中继（`--relay-addr/--relay-port/--relay-secret-env`）
→ 冒烟。两条必须对上的证据：

- `journalctl -u nycdesk-muxd` 里 `event=muxd_ready … relay=127.0.0.1:9444`
- `journalctl -u nycdesk-signaling` 里 `relay=127.0.0.1:9444 ttl=1m0s secret_fp=<8 hex>`，
  且与中继日志里的 `secret_fp` **相同**（不同就是两把密钥，客户端拿到票后中继回 `ERR bad_token`）。

回滚（§4）：恢复 `/root/nycdesk-muxd.service.bak` + 旧 `muxd` 二进制 → `daemon-reload` →
`restart`；中继与前端的改动是**纯增量**（多一个监听端口），不回滚也不影响原有直连链路。

## 6. 没做到 / 未验证（不许当"通过"）

1. **真蜂窝网络下的真机会话 = DEFERRED**。本机 e2e 用 `192.168.250.250`（不可路由的私网地址）
   模拟"候选不可达"，判据与回落路径是真的，但**没有在手机蜂窝网络 + 家里被控端**上跑过。
   三步验法：① 家里那台跑 `nycdesk_host.exe --via-signaling <公网>:8443 --listen 0.0.0.0:9443 --serve`；
   ② 手机关 WiFi 用蜂窝，主控端 `--via-signaling <公网>:8443 --code <码>`（**不带** `--via-relay`）；
   ③ 期望主控端先打 `transport_choice=relay`（不该出现直连的 18s 等待），宿主日志出现
   `session_link=relay`，会话跑通。验收标准是**主控端日志里那一行判定**，不是"看起来能连"。
2. **宿主并发两个观众 = DEFERRED**（架构改动，见 §2 第 1 条）。
3. **Android 主控端 = 归 NYCD-144**，本轮没改 `MainActivity.kt`，也没碰任何手机
   （`192.168.110.7:35053` 按用户指示完全不使用）。
4. **线上旧 `muxd` 的其它行为未验证**：除三路分流外，旧二进制有没有限流、连接数上限、
   PROXY protocol 之类，仓库里没有源码可比对（`docs/ingress.md` §5 已写明）。
5. **Linux 整包 ctest 未跑通**：`common-gcc-debug` 在 Linux 上编不过，卡在
   `tests/native/host_parent_gone_test.cpp:27  #include <windows.h>`——这条在 `main` 里也是
   无条件列进 `native/CMakeLists.txt:133`，**是既有问题，不是本轮引入**，本轮没顺手改
   （超出任务书）。本轮 Linux 侧验到的是 `nycdesk_common` 库 + 新测试 TU 编译通过。
6. **门禁 dup 的余量只有 +237**（不是黄区，但也不宽裕）：下一批开工前先抽公共段，再往上加
   大批新文件会有风险。没有抬 cap、没有删断言（§4.5）。

## 7. 排障速查

| 现象 | 先看哪一行 |
|---|---|
| 蜂窝下还是等 18s 才连上 | 主控端日志有没有 `transport_choice=`：没有 = 还在旧二进制；有 `direct` = `/24` 判据认为可达（查本机出接口地址） |
| 中继会话建立后立刻断 | 中继日志 `ERR bad_token` → 两侧 `secret_fp` 不一致（密钥两份） |
| 入口 0 字节回应 | 分流没生效：`nc` 那条冒烟（§3.6 ①）应回 `ERR bad_token` |
| 宿主只接直连不接中继 | `link_armed direct=1 relay=0` → 信令没给中继参数（`RELAY_REQUIRED`），客户端会打 `relay_unavailable … fallback=direct` |
