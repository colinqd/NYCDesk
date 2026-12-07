# 中继（relay）：让被控端在 NAT 后面也能被连上

这份文档只回答三件事：**中继长什么样**（字节级）、**它的信任边界在哪**、**客户端什么时候
走中继、什么时候回落到直连、什么时候必须报错**。部署动作（起服务、改 `muxd`、配端口）
不在这里，见 §7。

## 1. 为什么需要中继

被控端在家用 NAT 后面（内网 `192.168.110.228:47777`，公网端口没有映射）时，主控端
拿到的候选地址在公网上根本不可达。打洞（`signaling.candidate`）只在双方都有可预测的
UDP/TCP 映射时成立，家用 NAT 的对称型映射让它失败。剩下的唯一办法是**两端都主动连一台
公网机器**，由它把两条连接接起来——这就是中继。

中继不是"把会话交给服务器"：会话 TLS 仍然在两端之间**端到端**完成，中继只搬字节。

## 2. 拓扑与协议

```
主控端（手机） ──TCP──► 中继 addr:port ◄──TCP── 被控端（家里那台 PC）
      │                     │                        │
      └──── 会话 TLS 1.3 + pin 端到端贯穿两端 ────────┘
```

两端各自向中继说一行明文前导，中继按 `(session_id, role)` 把两条 TCP 接起来：

```
客户端 → 中继 : "NYCDESK-RELAY/1 <role> <session_id> <token>\n"
中继 → 客户端 : "OK <session_id>\n"   —— 票据校验通过，进入等待配对
                "PAIRED\n"          —— 对端已到，下面就是纯字节
                "ERR <reason>\n"    —— 任一失败，随后连接被关闭
```

- `role` 是 `host` / `viewer`，必须与票据里的一致（`ERR role_mismatch`）；
- `session_id` 也在票据里绑着，重复声明是为了让"连接自称的身份"与"票据授予的身份"
  交叉验证（`ERR session_mismatch`）；
- `token` 是 base64url + 点号分隔，不含空格，所以按空白切分没有歧义；
- `PAIRED` 之后这条流里**只有会话 TLS 记录**，中继不解析、不改写。

**为什么必须"先明文后 TLS"**：中继不持有任何一端的证书私钥，它无法终止 TLS，所以票据
只能走明文控制面。这一行里没有会话内容（没有画面、没有键鼠、没有口令），只有一次性票据。

**为什么这一行能和 TLS 分流在同一个端口上**：TLS 记录的 content type 恒为 `0x16`，
而前导行的首字节是 `'N'`（`0x4E`）。一个字节就能判别，且判别方不需要解析任何东西。
生产上 8443 由 `muxd` 前置：首字节 `!= 0x16` → 中继（`127.0.0.1:9444`），
TLS 且 SNI 命中 `nycdesk-tunnel.` → 会话隧道，其余 TLS → 信令（`127.0.0.1:9443`）。

## 3. 信任边界（必须读这一段）

中继**能**做的事：

| 能力 | 后果 |
|---|---|
| 看连接元数据（源 IP、时间、`session_id`、角色、票据、双向字节数与节奏） | 流量分析：能推断"什么时候在用、用了多久、传了多少"，不能得到内容 |
| 断开任意一条会话 | 拒绝服务（可用性问题，不是保密性问题） |
| 丢弃/延迟字节 | 会话卡顿或断开；篡改会破坏 TLS 记录，两端握手/解密失败 |
| 拒发票据之外的连接 | 只有持票者能入会（票据由信令签发） |

中继**不能**做的事：

- 读画面、键鼠、远程解锁口令——它们在会话 TLS 1.3 里，密钥只在两端；
- 伪造一条输入或改写一帧——改了就不是合法 TLS 记录，对端直接失败；
- 跨会话挪用票据——票据绑 `session_id` + `role` + 代数，且**一次性**；
- 冒充被控端——会话身份判据是 pin，中继不持有被控端证书私钥。

**但它把信任的压力推到了信令服务器上**：票据由信令签发，能签票据的人可以让自己的
连接加入任意会话。这与 `docs/session-identity.md` 里已经写明的「服务器可信」模型是
同一件事，不是新增的假设：

- 会话 pin 若来自**手填**或**签名 manifest**，服务器（连带中继）无法冒充被控端——
  它签得出票据，但出示不了那张证书；
- 会话 pin 若来自 `lookup_reply` 下发（服务器转述），那么能改这条回包的服务器本来就能
  把客户端引到另一台机器上。中继没有让它变得更糟，但也没有让它更好。

**票据是一次性的**：用过的票再连会被 `ERR replay` 拒；同一会话重新授权会按代数 +1
重签，旧票被 `ERR superseded` 拒。这条性质是"断链必须重新申请授权"的原因——能自己
重连的票等价于长期凭据。

## 4. 客户端行为：中继、直连、报错

> 局域网直连的完整链路（输入规则、界面每一级状态、首帧/断开/重连、真机收尾步骤）
> 见 `docs/lan-direct.md`。本节只讲中继与直连的**选择**。

主控端（Android）在 `signaling.connect` 之后申请中继授权（`signaling.relay` 105，推送语义），
然后按下面这张表决定：

| 情况 | 行为 | 为什么 |
|---|---|---|
| 服务器回 `RELAY_REQUIRED`（没配中继）或 `VERSION_UNSUPPORTED`（旧服务端不认识 105） | **回落直连候选**，日志一行说明 | 这是部署事实，不是故障；中继支持之前的既有行为必须原样保留 |
| 拿到授权且未过期 | **走中继**（会话 TLS 仍按 pin 校验） | 这是 NAT 场景唯一能连上的路 |
| 授权 `expires_at_ms` 已过 | 报 `RELAY_GRANT_EXPIRED`，**不拨号、不回落直连** | 回落会把"票废了"变成一次直连超时，用户在外面只看到"连不上" |
| 中继 TCP 连不上/超时 | 报 `RELAY_UNAVAILABLE` | 链路问题，可换网络重试；文案必须与"票废了"分开 |
| 中继回 `ERR <reason>` | 报 `RELAY_REJECTED`，带原因 | 同票重试只会再被拒一次 |
| 中继配对超时（对端没来） | 报 `RELAY_REJECTED`（`pair_timeout`） | 这张票已经死了，重试同一张没有意义 |
| pin 不匹配 | 既有 `TLS_PIN_MISMATCH`，**不重试** | 中继不改变身份判据（NYCD-34 的教训） |

**降级的唯一形态是"没有授权 → 直连"**，它是静默的、也是有意的。除此之外任何失败都必须
让用户看见，且文案要指出下一步动作（重新发起连接 / 换网络 / 让被控端上线）。

### 4.1 桌面 CLI 的自动判定（2026-12-04，NYCD-145；2026-12-05 与 NYCD-146 合流）

`nycdesk_client` 不带 `--via-relay` 时不再"先死拨候选 6 秒再报错"。lookup 之后先答**列表级**
的问题：这一批候选里还有没有值得拨的？

判定分两层，职责不重叠：

1. **可达性（决定性）** —— `native/common/include/nycdesk/session/candidate_reach.hpp` 的
   `DialableCandidateCount` / `ChooseDirectAttempt`。它不自己分类地址，用的是
   `net/candidate_race.hpp` 的 `AssessCandidate`（NYCD-146 的端口映射与竞速在用同一份：
   同网段 / 公网 / 中继 / 拨了也白拨，前缀感知、含 CGNAT 与链路本地）。
   一条值得拨的都没有 → **一次都不拨**，直接申请中继票。
2. **竞速（优化）** —— `net::RaceCandidates`：并行拨多条，同网段优先、公网/中继错开 300ms，
   先连上的赢；整轮上限 2.3 秒。

两层分开的理由：可达性是"拨了白拨"，竞速是"谁先连上"。混在一起会让"全都不可达"表现为一次
注定失败的竞速，日志里看不出真正的原因。

| 候选（本机在 10.69.x 的移动网络） | 归类 | 结论 |
|---|---|---|
| 家里的私网地址 `192.168.110.228` | `kUnusable`（私有的异地地址） | 先申请中继 |
| 端口映射出来的公网地址 `203.0.113.7` | `kWan` | 交给竞速 |
| 同网段私网地址（家里同一个网络） | `kLan` | 交给竞速（第一条先发） |
| `kind=relay` 的中继地址 | `kRelay` | 不算直连目标 |

日志：

- `transport_choice=relay|direct candidates=N dialable=M local=…` —— 第一层的结论与依据；
- `candidate_race winner=…:… kind=… elapsed_ms=…`（或 `candidate_race failed status=…`）—— 第二层；
- 回落时 `relay_unavailable code=RELAY_REQUIRED fallback=direct`；直连失败（链路层错误，白名单
  `IsRelayRetryable`）而服务器提供中继时会再试一次中继：`transport_fallback=relay reason=…`。

判错的两种代价不对称：判成"到不了"其实是能到的（多一次往返，中继不可用时自动回落直连）；
判成"到得了"其实是蜂窝网络（用户吃满一个超时然后还是失败）。所以全不可达时先申请中继。

`--via-relay` 仍然**强制**走中继：那时这一层判定不生效，候选只作 `endpoint` 的兜底值。

错误码（`protocol/schema/errors.toml`，schema_rev 16）：

| 码 | id | retryable | 含义 |
|---|---|---|---|
| `RELAY_GRANT_EXPIRED` | 24 | false | 票已过期（本地按 `expires_at_ms` 判，或中继回 `ERR expired`） |
| `RELAY_UNAVAILABLE` | 25 | true | 中继不可达（拒绝/超时/DNS） |
| `RELAY_REJECTED` | 26 | false | 中继拒票（`bad_token`/`replay`/`superseded`/`role_taken`/`pair_timeout`） |

## 5. 实现落点

| 端 | 文件 | 做什么 |
|---|---|---|
| 中继服务 | `server/signaling/internal/relay/relay.go` | 监听、票据校验、配对、双向透传、空闲/僵死断开、`/metrics` |
| 票据 | `server/signaling/internal/relaytoken/` | HMAC-SHA256 签发/校验，TTL 60s，一次性（replay 窗口） |
| 授权 | `server/signaling/internal/registry/peer.go` `RelayTo` | 按会话内每个连接各签一张票并推送 105（角色取自连接身份，不由客户端自报） |
| 入口 | `server/ingress`（`cmd/muxd` + `internal/muxd`） | 8443 一个端口按首字节/SNI 分流到信令 / 隧道 / 中继；**可重建**（2026-12-04 之前线上那份没有源码） |
| 被控端 | `native/common/src/transport/relay.cpp` `DialRelay`、`session/host_runner.cpp` `AcquireSessionSocket` | **同时**监听本地端口并接受推送来的中继票，先到先得；每条会话打 `session_link=direct\|relay\|udp`（NYCD-164 起带 `local=`/`remote=`/`rtt_ms=`） |
| 桌面主控端 | `native/client/main.cpp`、`session/candidate_reach.hpp`（列表级判定）、`net/candidate_race.hpp`（竞速，NYCD-146）、`transport/relay.cpp` `DialSessionOrRelay` | 默认按候选可达性自动选传输（见 §4.1）；`--via-relay` 是"强制走中继" |
| **Android 主控端** | `apps/android/app/src/main/java/com/nycdesk/app/net/RelayPrelude.kt` | 前导的格式化/解析/拨号（逐字节对齐 native） |
| | `.../net/RelayEndpoint.kt` | 授权参数、过期判定、三类失败（`RelayException`）、回落判据（`RelayPolicy`） |
| | `.../net/SessionClient.kt` `openTransport()` | 唯一的传输分岔点：中继前导 vs 直连；TLS 与 pin 校验一行未改 |
| | `.../MainActivity.kt` `requestRelayGrant()` | 申请授权、`RELAY_REQUIRED` 时回落直连 |

前导协议**不进** `protocol.toml`：它是部署形态的控制面，不是会话消息。把它塞进会话协议
会让"会话"认识部署拓扑；两侧实现各有一份单测互相独立地钉住同一个字符串
（`tests/native/relay_prelude_test.cpp`、`apps/android/app/src/test/.../RelayPreludeTest.kt`）。

## 6. 验证到哪一跳（如实口径）

已验证（2026-12-04，NYCD-145）：

- **真中继 + 真信令 + 真入口 + 真宿主 + 真客户端**跑通一次中继会话，且同一个宿主进程
  随后又跑通一次局域网直连会话（`tools/test/e2e/relay-dual-e2e.sh` 场景 1；宿主日志
  `session_link=relay` / `session_link=direct`，中继日志 `relay_paired`）；
- 远网主控端的自动判定：候选 = 到不了的私网地址时 **1383ms 内**经中继建立会话
  （同一场景修复前：拨满 18322ms 后失败，见报告的"红证据"）；
- 服务器没配中继时：`relay_unavailable code=RELAY_REQUIRED fallback=direct`，同网段照旧直连成功；
- 入口的首字节分流：一条假票的明文前导经 8443 到达中继并拿到 `ERR bad_token`
  （不是被入口吞掉 0 字节）；
- 前导行的**字节顺序**：先一行明文前导，`PAIRED` 之后的第一个字节是 `0x16`
  （`RelayPreludeTest.dial_sendsPreludeFirstThenTlsClientHello`，假中继逐字节断言）；
- 三类失败的区分（过期 / 不可达 / 拒票）与"过期不拨号"；票据一次性与代数作废（Go 单测）。

已验证（2026-12-05，**生产服务器**，由运维执行，不是本机）：

- 换掉线上旧 `muxd`、起中继、信令加 `--relay-*` 后，经公网入口走通一次真实中继会话：
  `session_link=relay`、`relay_prelude=pairing_done`、`session.done sent=1 received=1`；
- 生产日志三处对得上：信令 `relay=100.27.204.28:8443 ttl=1m0s secret_fp=bd2fbcaa`、
  中继监听 `127.0.0.1:9444`、入口 `event=muxd_ready … relay=127.0.0.1:9444`。
  **这一跳同时也验出了文档的错误**：`--relay-addr` 曾被写成中继的绑定地址（`127.0.0.1`），
  客户端于是去拨自己的回环——见 §7 第 4 条与 `docs/ingress.md` §3.5。

未验证（需要真机/终端用户动作）：

- Android 经**真实中继**与真实被控端完成一次端到端会话（本次验的是 CLI 客户端；
  Android 侧的候选判定归 NYCD-144 跟进 `candidate_reach.hpp` 的同一条判据）；
- 蜂窝网络真机（用户自己点，`DEFERRED`）。

## 7. 部署要点

**可执行的完整步骤（含回滚）在 `docs/ingress.md` §3**：建密钥 → 装中继（绑定
`127.0.0.1:9444`）→ 信令加 `--relay-addr <公网入口> --relay-port 8443 --relay-secret-env`（下发地址，
不是绑定地址）→ 装入口单元（`-relay 127.0.0.1:9444`）→ 冒烟三步。这里只列不可省的约束：

1. 中继与信令必须共用同一把 HMAC 密钥（密钥只走环境变量/文件，**不进命令行**）。两侧启动
   日志的 `secret_fp=` 必须相同；不同就是两把密钥，表现为客户端拿到票后中继回 `bad_token`。
2. 中继只监听回环（`127.0.0.1:9444`），公网入口是 8443 上的 `muxd`（`server/ingress`）。
   多开一个公网端口就多一份暴露面，而 8443 上一个字节就能分开两种流量。
3. 入口必须在**解析 TLS 之前**先判首字节：`!= 0x16` → 中继后端。顺序不能反——先按 TLS
   解析只会得到"不是 TLS"，把中继流量丢给信令后端，表现是"授权拿到了但连上就被踢"。
   入口把分流读走的字节**原样先写回后端**，少了这一步后端看到的握手是残缺的。
4. 信令需要配置 `--relay-addr/--relay-port`（否则 `RelayTo` 回 `RELAY_REQUIRED`，
   客户端按 §4 回落直连）。**这一对是"下发地址"，不是中继的绑定地址**（2026-12-05 生产
   部署踩过一次，症状在客户端侧：`relay_dial=failed phase=tcp peer=127.0.0.1:9444` →
   中继建链失败（Timeout））：

   | 形态 | 中继 `-listen`（绑定） | 信令 `--relay-addr/--relay-port`（下发） |
   |---|---|---|
   | 经 8443 入口（推荐） | `127.0.0.1:9444` | `<公网IP或域名>:8443`（客户端拨入口，首字节 `'N'` 由入口分流到 9444） |
   | 独立端口 | `0.0.0.0:3002` | `<公网IP>:3002`（客户端直接拨中继） |

   信令启动时若发现下发地址是回环，会多打一行 `relay_advertise_loopback …`（不阻断启动，
   同机联调时回环是对的；经入口部署时看到它就是配错了——客户端会去拨它自己的回环）。
5. 被控端**只需要** `--via-signaling`：中继与直连是同时武装的两条路，没有"切模式"这种参数。
   `--via-relay` 仍被接受但已不改变行为；`--relay-reauth/--relay-sessions/--relay-wait-ms`
   已删除（长驻统一由 `--serve` 承担）。
