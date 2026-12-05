# NYCD-147 UDP 打洞（ICE-lite 风格）第一段：信令撮合 + STUN + 探测 + 可靠 UDP 通道 + 3 秒回退

分支 `feat/NYCD-147-udp-punch`，head **`1e6febff`**，起点 main `437db8c6`、已并入当前 main `fc8b204a`
（NYCD-146 多候选竞速/端口映射），本地提交（**未 push、未开 PR**，
用户 2026-11-26 明确「暂不同步 GitHub」）。所有数字都是本机当轮实测，命令写在对应小节里；
**没跑过的写 DEFERRED + 三步验法，不冒充通过**（§10）。

## 0. 结论

1. **协议扩到了 schema_rev 23**：`PunchEndpoint` + `NatMapping` + `punch_offer(113)` / `punch_reply(114)`，
   生成物 12 个文件、消息总数 51、错误码 31。
2. **服务端不做自造消息，改标准 STUN**：RFC 5389 Binding + XOR-MAPPED-ADDRESS + OTHER-ADDRESS，
   主端口与 port+1 两条 socket，跨进程实测「20 字节请求 → 44 字节响应（2.20×）」，
   XOR-MAPPED 端口与客户端本地端口逐位相等，非 STUN 载荷（4 类）一条都不回。
3. **打洞在真实报文顺序下工作**：锥型↔锥型打通，并且**打洞之后再开 5% 丢包**仍能搬完 64 KiB；
   一端对称、一端锥型也打通（靠 peer-reflexive 学习）；**对称×对称 0 ms 判死**（不白打 3 秒）。
4. **可靠 UDP 通道扛得住丢包**：5% 丢包 + 0~20 ms 乱序下 1 MiB **逐字节正确**
   （`received=1048576 verified=1 stalls=0 retx=68 rto_fires=60 fast_retx=8`）。
5. **失败可读且必须回退**：入站被完全过滤时 3 秒整给出
   `打洞超时 3000ms：20 轮探测、目标 2 个、收到 0 个探测 / 0 个 ack …` 并置 `fallback_required=true`；
   把这一位和这句原因换成「连接超时」时三条断言立刻变红（§7 R2）。
6. **没做到的**：真机/外网实际打洞、TLS 会话跑在 UDP 通道上（本机 MinGW 无 TLS 实现）、
   第二段（保活/路径失效重打洞/多候选竞速）——见 §10。

## 1. 改了什么

### 1.1 协议（schema 源头，生成物一律重新生成）

| 位置 | 改动 |
|---|---|
| `protocol/schema/protocol.toml:206` | 头部注记 schema_rev 23 的扩了什么 |
| `protocol/schema/protocol.toml:298` | 枚举 `NatMapping = [Unknown, EndpointIndependent, AddressDependent, AddressPortDependent]` |
| `protocol/schema/protocol.toml:318` | `struct PunchEndpoint`：`observed_addr/observed_port/local_port/supports/mapping/ticket` |
| `protocol/schema/protocol.toml:1371-1399` | `signaling.punch_offer(113)`、`signaling.punch_reply(114)`（回执并回传对端 endpoint） |
| `protocol/codegen/model.py` | `SIGNALING_COUNT` 12→14 |
| `protocol/schema/errors.toml`、`profiles.toml`、`tools/ci/rules.toml` | `schema_rev` 22→23（`[contract].schema_rev_max` 跟着走） |

**没有自造「服务器观测地址」消息**：观测地址走 STUN，`PunchEndpoint.observed_*` 只是把 STUN 结果
传给对端的载荷。自造的 `punch_probe(113/114)` 在 2026-12-04 按 Captain 拍板删除。

### 1.2 服务端（Go）

| 位置 | 行数 | 作用 |
|---|---|---|
| `server/signaling/internal/stun/stun.go` | 161 | Binding Request 编解码、XOR-MAPPED-ADDRESS、OTHER-ADDRESS |
| `server/signaling/internal/stun/server.go` | 136 | 两条 UDP socket（主 + port+1），只回 Binding，其它一律不回 |
| `server/signaling/internal/registry/punch.go` | 74 | 打洞撮合：`SubmitPunch` 非幂等、覆盖式，`supports=false` 也照转 |
| `server/signaling/internal/app/server.go:534` | — | 信令分发 `MsgSignalingPunchOffer` → `PunchReply` |
| `server/signaling/internal/app/launch.go` | — | `--stun-addr`：随信令进程一起开 STUN |
| `server/signaling/cmd/stun/main.go` | 47 | 独立进程的薄壳（只有 flag + Start/Close） |
| `packaging/linux/nycdesk-stun.service` | — | systemd 单元（见 §9） |

`Registry.DetachPeer` 会清掉对端 endpoint：断线的对端不能留在撮合表里被下一次会话当成活地址。

### 1.3 客户端（native/common）

| 位置 | 行数 | 作用 |
|---|---|---|
| `native/common/include/nycdesk/transport/udp_socket.hpp` + `src/udp_socket.cpp` | 198 | 绑定（`bind_to` 顺手回填内核分配的真实端口）、`sendto`、`recvfrom` |
| `native/common/include/nycdesk/transport/stun.hpp` + `src/stun.cpp` | 119 | 客户端 Binding、XOR-MAPPED 解析、映射行为探测（两条 server 求比较） |
| `native/common/include/nycdesk/transport/udp_stream.hpp` + `src/udp_stream.cpp` | 441 | 20 字节头（ticket/seq/ack/ack_bits）、SACK、RTO 指数退避、Reno 拥塞退避 |
| `native/common/include/nycdesk/transport/udp_punch.hpp` + `src/udp_punch.cpp` | 346 | 150 ms × 20 轮、多目标、peer-reflexive 学习、对称×对称判死 |
| `native/common/include/nycdesk/session/p2p_path.hpp` + `src/p2p_path.cpp` | 71 | `OpenUdpPath`：打洞 → 结果/原因/`fallback_required` → 交出可靠通道 |
| `native/common/src/transport/be_wire.hpp` | — | 大端读写（编解码共用，避免第三份手写） |
| `native/common/include/nycdesk/transport/net_platform.hpp` | 122 | `NetUdpBackend{open, bind_to(回填端口), sendto, recvfrom}` + `PlatformUdp()` |
| `native/win_media/socket_win.cpp` / `native/linux_media/socket_linux.cpp` | — | 各一张 UDP 表；`DescribeSockaddrIn` 在 common 里解释 16 字节 sockaddr_in |

`sockaddr_in` 的字节布局解释放在 common、**只写一份**，平台层只做 `socket/bind/getsockname/sendto/recvfrom`，
符合 README 的四层归属（平台层不许有业务逻辑）。

### 1.4 测试

| 位置 | 行数 | 作用 |
|---|---|---|
| `tests/native/udp_nat_sim.hpp` | 452 | 用户态 NAT：锥型 / 对称型 / 全过滤；确定性丢包 + 乱序 + FakeClock；跨 NAT 内网地址不可达 |
| `tests/native/udp_test_support.hpp` | 149 | `MakeUdpHost` / `TestStunServer` / `DrivePunch` / `TransferBytes` |
| `tests/native/udp_stream_test.cpp` | 124 | 1 MiB @5% 丢包 + 乱序；外来 ticket 拒收 |
| `tests/native/udp_punch_test.cpp` | 251 | STUN 编解码（RFC 5769 向量、手写回包、四类坏包）+ 打洞四种场景 |
| `tests/native/p2p_path_test.cpp` | 104 | 打通给出通道；失败给可读原因 + 要求回退；socket 开不出不等待 |
| `native/CMakeLists.txt` | — | 三份测试源 + 四条 ctest 套件（`udp_stream/udp_punch/udp_stun/p2p_path`） |

`tests/native/types_test.cpp`、`codec_compile_check.cpp` 的消息数断言 49→51（schema 扩了 2 条）。

## 2. 根因（为什么必须这么写）

**为什么不能只有一条「服务器告诉我对方地址，我发一个包过去」**：NAPT 的三种映射行为里，
只有端点无关型（锥型）才让「往对端观测地址发一个包」成立；端口相关型（对称型）下，
对端看到的公网端口**必然不等于**它发包时用的那个映射，往观测地址打过去的包落在没人认领的映射上。
所以：多轮（20）、短间隔（150 ms）、多目标（observed + local + 学到的 peer-reflexive），
**并且两端都对称时直接判死**——这一步不是优化，是「不要让用户白等 3 秒再看到超时」。

**为什么必须自己实现可靠层**：UDP 上跑会话 TLS 需要一条字节流；直接上 QUIC 要引入整套 TLS 栈
（与本仓库既有 Schannel/OpenSSL 双实现冲突），而打洞场景的丢包模式是「短时丢、短时乱」——
足够 20 字节头 + SACK + RTO 退避覆盖，且能在一屏内被审计。**关掉重传的实验证明它不是装饰**（§7 R1）。

**为什么失败原因要单独成一个结构**：任务书最贵的一条纪律是「打洞失败不许静默成直连超时」。
NYCD-34 / NYCD-40 的教训是**分类**会把安全/策略错误洗成超时；这里把「失败分类 + 人读原因 +
必须回退」做成 `UdpPathResult` 的字段，调用方拿到 `fallback_required=true` 就必须走下一级，
`reason` 直接进日志与界面。R2 就是把这三样一起换掉，看断言是否变红。

## 3. 证据：绿

### 3.1 原生单测（MinGW）

```
cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug
ctest --test-dir ../build/ci/common-mingw-debug -E local_input
→ 100% tests passed, 0 tests failed out of 76   （82.75 s，并入 main 之后的树；未合并时是 73）
```

打洞与可靠流逐条输出（`./nycdesk_tests.exe --filter=udp`，12 个用例、0 失败）：

```
[punch cone->cone] state=1
[punch cone->cone] stream moved=65536 bytes
[punch sym->cone] state=1 elapsed=8ms
[p2p_path punched] punched=1 reason=打洞成功 peer=10.0.1.2:39524 rounds=1 probe_tx=1 probe_rx=1 ack_rx=1
[udp_stream] 1MiB: received=1048576 verified=1 stalls=0 segments_tx=1260 rx=1179 retx=68
             rto_fires=60 fast_retx=8 ooo=565 dup=287 net_dropped=97 reordered=1535
```

锥型↔锥型那一条的**后半段**是关键：打通之后才 `net.SetLoss(0.05, 424242)`，
再搬 64 KiB —— 证明交出去的是同一条能扛丢包的通道，不是「能打洞但传不动」。

### 3.2 STUN 跨进程（Python 客户端 × Go 服务端，互不共享一行代码）

```
go build -o ~/.capy/work/nycd147/stun.exe ./cmd/stun
~/.capy/work/nycd147/stun.exe -addr 127.0.0.1:34780
→ stun 2026/12/05 08:59:04 listen=127.0.0.1:34780 alternate=127.0.0.1:34781

request=20 bytes response=44 bytes ratio=2.20x reply_from=('127.0.0.1', 34780)
type=0x0101 len=24 cookie=0x2112a442 txid_match=True
xor_mapped=('127.0.0.1', 60990) local=('127.0.0.1', 60990) match=True
other_address=('127.0.0.1', 34781)
```

安全点（§9 三条中的两条由这段实测）：响应 44 B = 请求的 **2.20×**（< 3× 上限）；
四类非 STUN 载荷**一条都不回**：

```
garbage-32B   -> no reply (ok)
bad-cookie    -> no reply (ok)
allocate-req  -> no reply (ok)
truncated-8B  -> no reply (ok)
```

取证进程用完即停（`Stop-Process` → 端口 34780/34781 已释放），不留后台监听。

### 3.3 Go 测试（含 `-race`）

```
cd server/signaling && go vet ./... && go test ./... -race -count=1 -p 1
→ 全部 ok（internal/stun 1.48s、internal/registry 7.46s、test/e2e 5.71s、test/qa 26.00s …）
```

第一次并行跑 `-race` 时 `internal/relaytoken` 报 `[build failed]`，**单跑该包 ok**；
同轮还出现 `runtime: cannot allocate memory`（ctest / runall / Linux 构建同时在跑）。
改 `-p 1` 串行后全绿——这是机器内存压力，不是代码问题。

### 3.4 门禁

```
python protocol/codegen/gen.py --check → 12 file(s) up to date (schema_rev=23, messages=51, errors=31)
python tools/ci/runall.py              → 10/10 PASS（contract 29 项、common_sync 71 文件缺 0、secret 0 泄漏）
python tools/ci/runall.py --selftest   → 44/44 DETECTED
python tools/ci/rules_guard.py --update-lock --why "..."
python tools/ci/dupcheck.py --update-baseline
dup [pass] 17010/1147353 (=1.4825%) cap=17210(1.50%) headroom=200 input=f6dbbc5be9b9   ← 并入 main 之后
```

`dup` 在并入 main 之后是 **PASS（headroom 200）**；`dup` 在只含本任务的树上曾是 YELLOW **+180**（16487/1111107，`input=6eb47b195678`）。按 Captain 指派抽了两处公共段（见 §3.5），
headroom 从 **+25 → +180 →（并入 main 后）+200**，全程**没有动 cap、没有改任何阈值**（`ratio_max` 仍是 1.5%，`max_blocks` 仍 10）。

## 3.5 公共段抽取（Captain 2026-12-05 指派）

标准是「同一件事只应有一份实现」，不是「让数字变绿」。三处都抽了，另有三处**判定为不该合并**：

| 抽走的块 | 原来多少 token | 现在 | 为什么它是一件事 |
|---|---|---|---|
| `host_instance_linux.cpp:179 ↔ host_instance_win.cpp:193` | 73 | `common/platform/host_instance.hpp` 新增 `HostInstancePrecheck()` | 「已持有 / 实例目录为空 / 测试档位被生产占用」三条前置与**它们的顺序**是契约（"已持有"必须先判，否则会被 `no_app_data_directory` 掩盖真实原因），两个平台各写一遍迟早分叉 |
| `capture_dxgi.cpp:43 ↔ capture_gdi.cpp:39` | 70 | `win_internal.hpp` 新增 `BeginCaptureInit()` | 头部注释本来就写着「GDI 与 DXGI 的 Init 前半段本来就逐字相同」，只是上次只抽了 `ResolveCaptureTarget`；提 DPI 感知必须先于枚举显示器，这条顺序也只该有一份 |
| 本任务自己新写的 UDP 平台表 | 98 | 仍在（见下） | 抽不动：两个平台各自的一次系统调用序列，`net_platform.hpp` 里已经写明"这两步平台语义确实相反" |

**判定为不该合并、故没动的三处**：

1. `linux_media/socket_linux.cpp:87/122 ↔ win_media/socket_win.cpp:75/106`（84+84）——
   `ListenTcp` / `ConnectTcp`。`net_platform.hpp` 头部有一段现成的设计理由：POSIX 的 REUSEADDR 与
   Windows 的 EXCLUSIVEADDRUSE、Linux 常驻非阻塞与 Windows 建连后回阻塞，是**真的相反的语义**，
   硬合成一个算法需要一个「建连后是否回阻塞」的平台开关，那是伪抽象的开始。抽它是错的，所以我把它留在原处。
2. `ecdsa_verify.cpp:157 ↔ tests/ffi_smoke_test.cpp:472`（82）—— 测试里硬编码 P-256 SPKI 前缀是**故意的**：
   它与生产实现是两份独立拷贝，抽成共用常量会让这条测试失去"第二个来源"的意义。
3. `FileSenderTest.kt ↔ FileTransferControllerTest.kt`（91）、`client/main.cpp ↔ client_runner.cpp`（68）、
   `client/main.cpp ↔ viewport_ack_truth_test.cpp`（67）—— 这三块是 **import / #include 清单**，不是实现。

剩下 180 到 200 的差距，我建议的下一块是 `tls_openssl.cpp:767 ↔ tls_schannel.cpp:442`（69）的 `DialTls` 前半段
（参数与 pin 口径自检 → 建 TCP）。它确实是"同一件事"（pin 口径矛盾在 NYCD-34 上出过事故），
但它同时改两条 TLS 拨号路径、且本机 MinGW 侧没有能覆盖 `DialTls` 的用例，
在交付时间窗里动安全代码不划算——留作下一批，并且要**先补一条覆盖 pin 口径矛盾的用例**再抽。

## 4. 证据：红（先红后绿，命令与原文）

### R1 关掉重传 → 5% 丢包下会话卡死

做法：`native/common/src/transport/udp_stream.cpp` 的 `MaybeRetransmit()` 顶部临时插 `return;`
（记 `(void)now_ms;` 避开 `-Wunused-parameter`），重编后只跑 1 MiB 那条：

```
[udp_stream] 1MiB: received=87196 verified=1 stalls=201 segments_tx=205 rx=189 retx=9
             rto_fires=0 fast_retx=9 ooo=149 dup=29 net_dropped=22 reordered=247
FAIL udp_stream_test.cpp:78 CHECK_EQ 失败: result.received == kTotal，实际 87196，期望 1048576
[  FAILED  ] udp_stream_delivers_one_megabyte_under_loss_and_reorder（1 处断言失败）
```

恢复后同一棵树：`received=1048576 verified=1 stalls=0 retx=68 rto_fires=60`。
**这条断言确实在盯重传**，不是摆设。

### R2 把失败换成「连接超时」→ 三条断言同时红

做法：`native/common/src/session/p2p_path.cpp:51-52` 临时改成 `fallback_required = false;`
且 `reason = "连接超时";`：

```
FAIL p2p_path_test.cpp:87 CHECK 失败: result.fallback_required
FAIL p2p_path_test.cpp:88 CHECK 失败: result.reason.find("打洞超时") != std::string::npos
FAIL p2p_path_test.cpp:89 CHECK 失败: result.reason.find("走下一级") != std::string::npos
[  FAILED  ] p2p_path_udp_failure_is_readable_and_requests_fallback（3 处断言失败）
```

这就是「静默把打洞失败变成直连超时」这个行为在本仓库里的红信号。

### R3 对称×对称：0 ms 判死（这是场景本身的红）

```
[punch sym->sym] state=2 reason=两端都是端口相关型 NAT（对称型）：对端看到的端口与它发包用的映射必然不同，打洞无解，直接走中继
```

断言里同时钉了 `CHECK_EQ(net.now_ms(), 0u)`——**白打 3 秒**会立刻红。

### R4 入站全过滤：3 秒整，原因带数字

```
[punch blocked] state=2 elapsed=3000ms reason=打洞超时 3000ms：20 轮探测、目标 2 个、收到 0 个探测 / 0 个 ack —— 两侧之外的路径被 NAT 过滤掉了
```

断言：`3000 <= elapsed < 3300`、`probes_sent >= 18`、原因里必须出现 `3000ms`。

## 5. 回退分级与预算

```
LAN TCP → WAN TCP（NYCD-146 端口映射） → UDP 打洞（本任务） → 中继（NYCD-145）
```

| 级 | 预算 | 落地状态 |
|---|---|---|
| LAN TCP | 壳自己的直连预算 | 既有 |
| WAN TCP | NYCD-146 | 既有（另一线程） |
| **UDP 打洞** | **3000 ms**（`PunchConfig::timeout_ms`，150 ms × 20 轮） | **本任务**（`p2p_path.cpp:19` `OpenUdpPath`） |
| 中继 | NYCD-145 | 既有，不改 |

总预算 ≤ 6 秒。打洞这一级**唯一**允许把控制权交给下一级的出口是 `UdpPathResult.fallback_required`；
`p2p_path.hpp:11-13` 把这条写成契约注释，R2 是它的红证据。

## 6. 部署（systemd）—— 交付物给了 Captain，生产由 Captain 装

单元文件：`packaging/linux/nycdesk-stun.service`（完整内容就在那个文件里，含构建/安装/安全点注释）。

```
# 构成（server/signaling 目录下，只用 Go 标准库）
GOOS=linux GOARCH=amd64 CGO_ENABLED=0   go build -trimpath -ldflags "-s -w" -o nycdesk-stun ./cmd/stun

# 安装
useradd --system --no-create-home --shell /usr/sbin/nologin nycdesk-stun || true
install -m 0755 nycdesk-stun /usr/local/bin/nycdesk-stun
install -m 0644 nycdesk-stun.service /etc/systemd/system/
systemctl daemon-reload && systemctl enable --now nycdesk-stun
```

- **端口：UDP 3478（主）+ UDP 3479（= 3478+1，alternate）**，安全组两条都要放行，**不需要 TCP**。
  3479 是 RFC 5780 的「另一端口」：客户端从同一个 socket 换端口再问一次，两次的公网端口相同/不同
  就是锥型/对称型的判据。3479 绑不上**不算失败**（日志 `alternate=off`），客户端会把 NAT 映射报成
  `Unknown`，然后照常打洞、照常 3 秒回退。
- 与本项目其它端口完全分开：信令 8443/TCP、中继 9444、9443/8444 都不碰。
- 安全检查点（写进单元文件，让部署者能一眼核对）：① 只回答 RFC 5389 Binding，其它一律不回
  （§3.2 四类坏包跨进程实测）；② 不放大（44 B / 20 B = 2.20×，断言上限 3×）；③ **不把来源 IP 落盘**
  ——日志只有 `listen=`/`alternate=` 与启动错误，`registry/punch.go` 只把观测地址转给对端、不写文件；
  ④ `ProtectSystem=strict` + `ProtectHome=yes` + 无 capability + 非特权端口。

## 7. 未验证 / DEFERRED（含三步验法）

### 7.1 真机与外网实际打洞 —— DEFERRED

本机只能用用户态 NAT 替身（`udp_nat_sim.hpp`）。真 NAPT、运营商 CGNAT、企业防火墙的行为
只有真机能回答。三步：

1. 两台不同网络的机器（一台家宽、一台手机热点）分别跑 `nycdesk_host.exe` 与壳，配置里填同一个信令地址；
2. 信令 + STUN 日志里抓 `punch_offer` 的 `observed_port/local_port/ticket`，确认两端 `supports=true`、
   `mapping` 不是 `AddressPortDependent`；
3. 壳侧日志必须出现 `p2p_path=udp_punched peer=… rounds=…`，且**丢包率**（真机实测）下
   会话不中断；失败时必须出现 `p2p_path=udp_failed … → 走下一级`，**不许**只出现 `连接超时`。

### 7.2 TLS 会话跑在 UDP 通道上 —— DEFERRED（本机无 TLS 实现）

`DialSessionOverPunchedUdp` 只把可靠通道接到既有的 `DialSessionOver`（`p2p_path.cpp:58`），
**MinGW 的测试二进制里没有 TLS 实现**（common 只有 `session_tls.hpp` 接口 + 测试替身），
所以「TLS 握手在这条通道上真的完成」**本轮没有验证**。不许用「1 MiB 字节流逐字节正确」冒充它。
三步：

1. 在 MSVC 侧（Schannel）或 Linux 侧（OpenSSL，`tls_openssl.cpp`）把 `CreateTlsProvider` 接上，
   在 `session_tls` 之上跑一次完整握手；
2. 断言握手产物（导出密钥/证书链校验结果）与走 TCP 时逐字节相同；
3. 在握手中途注入 5% 丢包 + 乱序，断言握手仍成功、且失败时是 TLS 错误码而不是 `连接超时`。

### 7.3 Linux 全量 ctest —— 部分

- 仓库自己的 Linux 入口 `native/linux_media/container/run-ci.sh`（`NYCDESK_LINUX_CAPTURE=OFF`）：
  **BUILD-OK**，`100% tests passed, 0 failed out of 3`（`linux_media_transport_all_suites` 15 个用例全过）。
  这条覆盖了我改的 `linux_media/socket_linux.cpp` UDP 表与 common 侧 `udp_socket.cpp` 的编译与回环。
- `NYCDESK_LINUX_CAPTURE=ON`：configure 阶段失败，`No package 'openh264' found`
  （需要 `apt install libopenh264-dev` 或 `NYCDESK_OPENH264_ROOT`）。**未验证**，不是代码问题。
- **common 测试二进制的 Linux 阻断已修**（Captain 2026-12-05 指派）：`native/CMakeLists.txt` 里
  `win_media/socket_win.cpp` 按平台二选一（Linux 编 `linux_media/socket_linux.cpp`），
  `nycdesk_mingw_static_runtime ws2_32` 也收进 `if(WIN32)`。Windows 侧重编后仍 `73/73 passed`。
- **但这处修改在 Linux 上没能复验**：WSL 的 Ubuntu-22.04 现在起不来 ——
  `wsl -d Ubuntu-22.04 -e bash -c "uname -a"` 返回 `Wsl/Service/E_UNEXPECTED`（`vmmemWSL` 进程不存在，
  `wsl -l -v` 显示 Stopped），`wsl --shutdown` 后重试同样失败。起因是我为了给 MinGW 链接器腾内存执行过
  `wsl --shutdown`（当时 27.8 G 的机器只剩 3.2 G 空闲），此后 WSL VM 再也起不来。
  **所以"Linux 上 common 单测能跑多少"这一条本轮没有新数字**：已有的 Linux 证据只有上面那条 CAPTURE=OFF。
  下一步：宿主 WSL 恢复后跑
  `cmake -S native -B /tmp/n147 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=g++ -DNYCDESK_WERROR=ON
  && cmake --build /tmp/n147 -- -j 4 && ctest --test-dir /tmp/n147 -E local_input`，
  把新数字补进本节。

### 7.4 第二段（保活 / 路径失效重打洞 / 多候选统一竞速）—— 未开始

第一段只交付：撮合 + 探测 + 通道 + 一次 3 秒失败回退。保活、路径失效探测、
断线后用新 nonce 重打洞、LAN/WAN/UDP/中继四级的统一竞速，都留给第二段。

## 8. 顺手修的一处 Linux 构建阻断（main 上就有）

`tests/native/host_parent_gone_test.cpp`（NYCD-95）直接 `#include <windows.h>`、靠 `TerminateProcess`
杀壳进程，却在 `native/CMakeLists.txt` 里**无条件**进测试源清单与 ctest 套件清单——
Linux 上 `common-gcc-debug` 因此整个测试二进制编不过。改动：

- 源：挪进 `if(WIN32) target_sources(nycdesk_tests PRIVATE …) endif()`；
- ctest：`foreach(suite …)` 改成 `set(NYCDESK_TEST_SUITES …)` + `if(WIN32) list(APPEND … host_parent_gone)`。

Windows 侧行为不变（重编后仍 `73/73 passed`，`host_parent_gone` 仍在套件里）。

## 8.1 并入当前 main 的经过（先红后绿）

第一次试并 main（`fc8b204a`）：功能全绿（ctest 75/75、go -race、codegen 一致），但 dup
**17162/1139643，cap 17095，headroom −67（红）**；top10 分块与合并前完全相同，说明不是谁新写了重复，
而是两边净增代码一起把比例顶过 1.5%。当时我 `merge --abort` 退回 +25 的树，把判断交给 Captain。

按 Captain 指派抽完公共段之后重做这次合并（提交 `6306faa4`）：

```
（并入 main 后，抽完公共段）PASS dup 17010/1147353 (1.48%) cap=17210 headroom=200 files=778 input=f6dbbc5be9b9
```

冲突只有五处：三处生成物（`reports/stage-b-metrics.md` / `tools/ci/dup_baseline.json` /
`tools/ci/rules.lock.json`）重跑工具而不是手解；`native/CMakeLists.txt` 与
`native/common/src/transport/net_bsd.cpp` 是**两边语义都留**
（我的 `ResolveUdpAddress` + main 的 `EnumerateLocalIpv4`；我的 `udp_stream/udp_punch/udp_stun/p2p_path`
套件 + main 的 `candidate_race/port_map`）。

**一次自己造的坑，记在这里**：第一次解 `native/CMakeLists.txt` 时，脚本只替换了**第一个**冲突段，
残留的 `<<<<<<< HEAD` / `=======` / `>>>>>>> main` 被 CMake 当成套件名，于是 ctest 跑出
`<<<<<<<`、`HEAD`、`=======`、`>>>>>>>` 四条「用例」并报 `4 failed out of 81`。
两处冲突段都解开、重建构建目录之后 `76/76 passed`（提交 `1e6febff`）。
这正是 CREW「解完冲突立刻跑编译器」那条纪律要防的东西：`git merge` 干净、门禁全绿，ctest 才发现。

## 9. 门禁与棘轮

| 项 | 值 |
|---|---|
| `gen.py --check` | 12 文件 up to date（schema_rev=23, messages=51, errors=31） |
| `runall.py` | **10/10 PASS**（其中 dup 为 YELLOW） |
| `runall.py --selftest` | **44/44 DETECTED** |
| `rules.lock.json` | 已重签（2 个文件 / 50 个 key），why 写入命令历史 |
| `dup` | **17010 / 1147353 = 1.4825%**，cap 17210，**headroom +200（PASS）**，`input_digest=f6dbbc5be9b9` |
| dup 棘轮基线 | 已 `--update-baseline` 刷新到本次实测 |

dup 的口径说明见 §3.4/§3.5：并入 main 后 headroom 正好 200（阈线也是 200，再掉 1 就退回 YELLOW），下一批的候选块与「不该合并」的判定都写在 §3.5；我没有抬 cap。

## 10. 下一步建议（给 Captain 排期用）

1. **真机三步验法**（§7.1）需要两台不同网络的设备——这是唯一能给「CGNAT 下真能直连」下结论的实验。
2. **TLS-over-UDP**（§7.2）建议在 MSVC 侧做：Schannel 的 `tls_schannel_stream` 已经支持记录级
   写入（NYCD-132 加的 `WriteSomeLocked`），接到 `UdpStreamSocket` 上只差一层 `Socket` 适配。
3. **dup 公共段抽取**（跨线程）：`socket_win ↔ socket_linux` 的 TCP 辅助段、Android 两个测试文件、
   `capture_dxgi ↔ capture_gdi` 三对是最大三块，抽走任一块都能把 headroom 抬回 200 以上。
4. 第二段开工前先把「路径失效」的红用例写好：现在的替身已经能表达「打洞成功后 NAT 映射过期」。
