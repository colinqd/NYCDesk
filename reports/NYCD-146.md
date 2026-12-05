# NYCD-146 公布可达地址：路由器端口映射 + 多候选竞速

> 分支 `feat/NYCD-146-wan-candidates`；本文所有数字都在该分支 head 上实测（命令与输出贴在每节末尾）。
> 只做本地提交，不 push、不开 PR。

## 1. 根因

**被控端只登记了一条局域网候选，主控端又只会"挑一条串行拨"。** 两件事叠在一起，跨网络直连必然失败：

1. `native/host/main.cpp` 的 register 只 push 一条 `kind="host"` 的候选 —— 家里局域网的
   `192.168.110.228:7812`（现场实测）。手机在移动网络时，lookup 拿到的就是这一条，
   TCP 拨过去只能等超时。
2. 协议里 `signaling.register.candidates` **本来就是数组**，服务器也是原样转发的，
   所以缺的不是协议能力，而是**被控端根本没有第二份可公布的地址**：它不知道自己的公网
   IP 和路由器给自己开的外部端口。
3. 主控端 `native/client/main.cpp` 拿到候选表后按 priority 取最大的一条，
   `DialSessionOrRelay` 建链，默认 `connect_timeout_ms = 3000`（Android 侧实测是 6 秒）。
   只要那条不可达，真正能用的公网候选排在后面**一次都不会被拨到**。

现场原文（NYCD-144 在 Android 主控端留下的日志，2026-12-04）：

```
failed to connect to /192.168.110.228 (port 7812) from /10.69.150.157 ... after 6000ms
```

CLI 主控端的口径同病不同数：`ChannelConfig::connect_timeout_ms` 默认 3000（`native/common/include/nycdesk/transport/channel.hpp:58`），
一条不可达候选就是 3 秒，而且它后面那条公网候选永远轮不到。

为什么以前的修法没碰到它：NYCD-144 在 Android 主控端做了「候选可达性在拨号前判定」，
那解决的是**主控端不该盲拨**；但被控端仍然只有一条局域网候选，判定出来的结论只能是
"只能走中继"。也就是说，缺少的是**被控端这一侧的公网可达地址**，以及**主控端这一侧的并行拨号**，
这两件本任务补上。

## 2. 改了什么

### 2.1 端口映射（被控端）

| 文件 | 内容 |
|---|---|
| `native/host/port_map.hpp` | 接口与判据：`PortMapConfig` / `PortMapOutcome` / `PortMapState`；可注入的 `PortMapIo`（UDP 数据报 / HTTP / 默认网关）；三家协议的编解码声明；`PortMapSession`（协商 + 续租 + 回收）；`DecideWanRegistration()`（CGNAT 不登记的判据） |
| `native/host/port_map.cpp` | PCP（RFC 6887，60 字节定长 MAP 报文）、NAT-PMP（RFC 6886，12/16 字节 + 独立的 WAN IP 查询）、UPnP-IGD（SSDP 搜索 → 设备描述 → `GetExternalIPAddress` / `AddPortMapping` / `DeletePortMapping`）；协商顺序 PCP → NAT-PMP → UPnP；续租线程按租期/2（夹在 [30s, 租期]）重发；`Release()` 发 lifetime=0 / DeletePortMapping |
| `native/host/port_map_net.cpp` | 产品 IO：UDP（Winsock / POSIX `select`+`recvfrom`）、明文 HTTP/1.1（走 `transport::Dial`，不另开一套 socket 生命周期）、默认网关探测（`GetBestRoute` / `/proc/net/route`） |
| `native/host/main.cpp:1392`、`:1453`、`:1583` | 最小接线：连信令**之前**为监听端口协商映射 → `DecideWanRegistration()` 决定是否登记 → 成功时 push 一条 `kind="wan"`、`priority=50` 的候选；打印 `wan_map=ok/cgnat/private/unavailable`；启动后台续租 |

安全边界：

- 只映射 `config.port` 这一个端口、只映射 TCP，不做全端口映射；
- 公网 IP 只出现在 stdout 日志里，不写任何文件；
- 映射建出来但 WAN IP 是 CGNAT / RFC1918 时**不登记**（登记出去就是谎报可达性），
  并立刻 `Release()`，不在路由器上留没人用的映射；
- 续租失败保留旧映射与旧候选（不回退成"没有公网地址"），日志打 `wan_map=renew_failed`。

### 2.2 多候选竞速（主控端）

| 文件 | 内容 |
|---|---|
| `native/common/include/nycdesk/net/candidate_race.hpp` | 纯逻辑接口：`LocalV4`、`CandidateFamily`（lan / wan / relay / unusable）、`RaceOptions`（LAN 1s、WAN 2s、错开 300ms、slice 200ms、总预算 4s 安全网）、可注入的 `CandidateDialer`、`RaceCandidates()`、`CandidateFailureMessage()` |
| `native/common/src/net/candidate_race.cpp` | 分族（复用 NYCD-144 的语义：私有/链路本地/CGNAT 只能同网段直连，公网照拨，`kind="relay"` 自成一族）；并行拨号 + 首个成功即取消其余（slice 粒度，≤200ms 收手）；身份类错误（`PinMismatch` / `ChainIncomplete` / `InvalidArgument`）**短路整轮**，其余失败按候选归类 |
| `native/client/main.cpp:1111` | 接线：lookup 之后用 `RaceCandidates` 选入口，打印每条候选的结局与赢家，失败时把「为什么 + 该做什么」打到 stderr 并退出，而不是拿一条死地址继续等超时；中继路径不竞速（中继地址由服务器下发） |

新增的共享件（dup 门禁逼出来的公共段，不是新概念）：

- `native/common/include/nycdesk/net/ipv4.hpp`：严格的点分十进制解析，`lan_address.hpp` / 竞速 / 端口映射共用一份；
- `native/common/include/nycdesk/net/http_head.hpp`：明文 HTTP 头/体拆分与字段取值，UPnP 客户端与测试里的假 IGD 共用一份；
- `native/common/include/nycdesk/transport/net_local.hpp` + `native/common/src/transport/net_bsd.cpp`：本机 IPv4 + 前缀枚举（`getifaddrs` / `GetAdaptersAddresses`）。放在 net_bsd.cpp 是因为它是 common 里**唯一**一个已登记的 "用 `#if` 分派平台头" 的例外文件（与 getaddrinfo 同一条先例），主控端壳不再自己抄一份平台头。

候选模型按 ICE-lite 三代预留：`kind` 只影响**分族与预算**，不绑死地址形态。
`relay` 已经是独立一族；NYCD-147 的 `srflx` 只要是一个公网地址，现有逻辑自动按 WAN 处理，
不需要改竞速代码。

## 3. 红绿证据（每条都写明「我怎么让它红的」）

实验脚本：逐个把产品代码改成"旧的/错的"，重建 `nycdesk_tests` 跑对应套件，记录红，然后还原并重建确认回到绿。

### 3.1 竞速：错开时间改成 0

- 改：`RaceOptions::stagger_ms{300}` → `{0}`（等于丢掉"同网段优先"）。
- 红（原文）：
  ```
  FAIL candidate_race_test.cpp:198 CHECK 失败: result.winner.addr == "192.168.110.228"
  [  FAILED  ] candidate_race_lan_wins_when_both_reachable（1 处断言失败）
  FAIL candidate_race_test.cpp:213 CHECK 失败: wan_start >= 250
  [  FAILED  ] candidate_race_wan_starts_after_stagger_and_wins_when_lan_blackholes（1 处断言失败）
  ```

### 3.2 竞速：公网预算改回 6 秒（旧行为）

- 改：`wan_budget_ms{2000}` → `{6000}`。
- 红（原文）：
  ```
  FAIL candidate_race_test.cpp:229 CHECK 失败: result.elapsed_ms <= 2500
  [  FAILED  ] candidate_race_all_blackhole_finishes_within_budget（1 处断言失败）
  ```

### 3.3 PCP：opcode 写错（等于不实现 MAP）

- 改：`EncodePcpMapRequest` 的 `out[1] = 1` → `0`。
- 红（原文）：
  ```
  FAIL port_map_test.cpp:482 CHECK_EQ 失败: bytes[1] == 1，实际 0，期望 1
  [  FAILED  ] port_map_pcp_request_layout（1 处断言失败）
  FAIL port_map_test.cpp:612 CHECK 失败: nycdesk::IsOk(started)
  FAIL port_map_test.cpp:613 CHECK 失败: outcome.state == PortMapState::kMapped
  FAIL port_map_test.cpp:614 CHECK 失败: outcome.provider == "pcp"
  ```

### 3.4 回收：不发 lifetime=0（僵尸映射）

- 改：`Release()` 里 `ApplyLifetime(port, 0, ...)` → `config_.lease_seconds`。
- 红（原文）：
  ```
  FAIL port_map_test.cpp:641 CHECK_EQ 失败: third.lifetime == 0u，实际 3600，期望 0
  [  FAILED  ] port_map_pcp_maps_renews_and_releases（1 处断言失败）
  FAIL port_map_test.cpp:668 CHECK_EQ 失败: pcp.at(1).lifetime == 0u，实际 3600，期望 0
  [  FAILED  ] port_map_pcp_cgnat_wan_ip_is_reported_and_released（1 处断言失败）
  FAIL port_map_test.cpp:723 CHECK_EQ 失败: seen[1].lifetime == 0u，实际 3600，期望 0
  [  FAILED  ] port_map_natpmp_maps_and_releases（1 处断言失败）
  ```

### 3.5 CGNAT：100.64/10 当成公网可达

- 改：`ClassifyWanIp` 的 `100.64/10 → kCgnat` 改成 `→ kMapped`。
- 红（原文）：
  ```
  FAIL port_map_test.cpp:570 CHECK 失败: ClassifyWanIp("100.64.3.9") == PortMapState::kCgnat
  FAIL port_map_test.cpp:571 CHECK 失败: ClassifyWanIp("100.127.255.1") == PortMapState::kCgnat
  [  FAILED  ] port_map_wan_ip_classification（2 处断言失败）
  FAIL port_map_test.cpp:657 CHECK 失败: outcome.state == PortMapState::kCgnat
  FAIL port_map_test.cpp:659 CHECK 失败: !session.mapped()
  ```

### 3.6 还原后

```
restored: build_exit=0 race_exit=0 port_map_exit=0
用例 13 个，失败 0 个，断言失败 0 处
用例 12 个，失败 0 个，断言失败 0 处
```

### 3.7 其余断言怎么红的（同类做法）

- 「只有局域网候选时主控端等 6 秒」：`candidate_race_all_blackhole_finishes_within_budget` 断言
  `elapsed_ms <= 2500` 且 `>= 2000`，3.2 已实测能红。
- 「没有可达候选时文案给为什么 + 该做什么」：`candidate_race_private_other_subnet_is_not_dialed_at_all`
  断言 `dialer.calls() == 0`（一次都不拨）与文案含「同一」「中继」。把 `AssessCandidate` 的
  "私有地址异地"分支删掉，这条会变成"拨了"而红（与 3.1 同一机制，未单独再跑一遍）。
- 「假 IGD 的 SOAP 参数」：`port_map_upnp_maps_renews_and_deletes` 断言
  `<NewInternalPort>7812</NewInternalPort>` / `<NewProtocol>TCP</NewProtocol>` /
  `<NewLeaseDuration>3600</NewLeaseDuration>` 出现在 `AddPortMapping` 请求体里；
  改 `AddMappingArgs` 的任一字段即红。

## 4. 验证（分支 head 上实测）

| 项 | 命令 | 结果 |
|---|---|---|
| MinGW 全量构建 | `cmake --build D:/CapyData/build/nycd146 -j 8` | 0 error / 0 warning（`-Wall -Wextra -Wpedantic -Werror`） |
| MinGW ctest | `ctest -E local_input` | **71/71 通过**（基线 69 + 新增 candidate_race、port_map 两个套件；63s~88s） |
| 新增用例 | `nycdesk_tests --filter=candidate_race` / `--filter=port_map` | 13 例 / 12 例，全过 |
| MSVC 全量 | `NYCDESK_WIN_MEDIA_BUILD_DIR=... bash tools/build/build_win_media.sh` | `/W4 /WX` **零告警**，`PASS：win_media 构建成功` |
| Linux（WSL） | `cmake -S native/host -B $HOME/nycd146-host -G Ninja -DNYCDESK_OPENH264_ROOT=$HOME/oh264/usr` + `cmake --build` | **build_exit=0**（common + linux_media + `nycdesk_host` + `nycdesk_client` 全编过） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**；dup=16651 / cap=16704 / **headroom=53（YELLOW）**，input_digest `53da734653a7…` |
| 门禁自测 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| 协议无漂移 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |

dup 说明（CREW 要求连 input_digest 一起报）：基线本来只有 +135 余量，
新增 ~2400 行 socket/HTTP 代码后余量被吃穿；按「抽公共段、不抬 cap」处理了四轮
（IPv4 解析、HTTP 头拆分、TCP 拨号器、`transport::Deadline`、本机网卡枚举下沉），
从 −157 回到 **+53**（16651 / 16704）。剩余重复块几乎全是 C++ 的 include 块与"接口声明 vs 实现"
（`port_map.hpp` 的 `RecvFrom` 声明 ↔ `port_map_net.cpp` 的 override），不是可抽取的公共段。
**下一批补法**：把平台 UDP 的 bind/select 收发抽成 `transport` 里的一等公民（`Datagram` 契约），
`port_map_net.cpp` 与测试里的假服务器就能共用同一份，预计能再拿回 100~150 token，把余量推回 200 以上。

## 5. 未验证 / DEFERRED（真机与外网）

本环境没有公网 IP、没有可控路由器、也没有全局 IPv6，以下按"三步验法"交给用户/下一个人：

1. **真路由器端口映射（PCP / NAT-PMP / UPnP）** —— DEFERRED
   1) 家里路由器开 UPnP（或 PCP/NAT-PMP），被控端 `nycdesk_host --via-signaling ... --listen 0.0.0.0:7812 --pair-code <码>`；
   2) 日志里必须出现 `wan_map=ok provider=upnp|pcp|natpmp wan_ip=<公网IP> ext_port=<端口> int_port=7812`；
   3) 路由器管理页上能看到一条到 `7812` 的映射；停掉被控端后映射消失（`wan_map=released`）。

2. **跨网络 P2P 直连（主控端在移动网络）** —— DEFERRED
   1) 手机开热点/移动网络跑主控端（Android 由 NYCD-144/147 负责，本体只验 CLI：
      `nycdesk_client --via-signaling ... --code <码>`）；
   2) 客户端日志里应出现 `candidate_race candidate=<公网IP>:<端口> family=wan result=connected`
      与 `candidate_race winner=...`，并且 `pairing_ok ... candidate=<公网IP>:<端口>`；
   3) 同时在家里的被控端上看到会话建立（`session.start`），全程没有走中继。

3. **CGNAT 场景** —— DEFERRED（代码路径已由单测钉住）
   1) 在被控端网络是运营商 NAT 时启动，日志应为 `wan_map=cgnat wan_ip=100.64.x.x` **且不出现** `wan_map=ok`；
   2) lookup 里应只有局域网那一条候选（或 NYCD-147 的 srflx）；
   3) 主控端跨网络时应给出「被控端没有公布任何公网可达地址……用中继」这段文案，而不是等超时。

4. **IPv6 直连** —— DEFERRED，且**当前没有代码路径**：宿主的监听器是 IPv4-only
   （`OpenListener("0.0.0.0", port)`），登记 IPv6 候选会立刻变成一条"有人在听其实没有"的谎报。
   要做需要双栈监听器（另一件事）。竞速侧对 IPv6 字面量已按公网候选处理（`fe80::/余` 链路本地除外），
   单测覆盖了分类，未在真实 IPv6 网络上验过。

5. **Android / Dart 侧** —— 未改动（本任务只动 native）。Android 的候选路由归 NYCD-144，
   srflx 归 NYCD-147。

## 6. 已知限制

- 端口映射是**尽力而为**：路由器关 UPnP/PCP/NAT-PMP、或运营商 CGNAT 时拿不到公网地址，此时行为与改前一致（只有局域网候选 + 文案说清出路）。
- **局域网候选的挑选方式变了**：以前用「UDP connect 探一下内核会走哪张网卡」拿单个地址，现在枚举全部已启用网卡的 IPv4、再由 `lan_address.hpp` 的 `AddressScore` 挑（192.168 > 10 > 172.16-31）。多网卡（VPN / Hyper-V / WSL）机器上候选可能因此换一条；本机实测仍选 192.168.110.x。
- 续租拿到**不同**外部端口时不会重新登记（改登记要重连信令），只打 `wan_map=renew_failed` 并保留旧映射。这是一个已知的窄缝：路由器回收端口后候选会短暂失效。
- UPnP 的 `URLBase` 未处理（用 LOCATION 的 origin 拼 controlURL），个别 IGD 若把控制服务放在另一台主机上会失败。
- 竞速只拨 TCP，TLS 与身份校验在赢家上做一次（见 `candidate_race.hpp` 的说明）；竞速拿到的那条 TCP 连接用完即关，会话由 `RunClient` 重新建链。
