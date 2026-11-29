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
| 被控端 | `native/common/src/transport/relay.cpp` `DialRelay`、`session/host_runner.cpp` | `--via-relay`：不监听本地端口，等推送的授权后向中继拨号 |
| 桌面主控端 | `native/client/main.cpp` `--via-relay`、`transport/relay.cpp` `DialSessionOrRelay` | 同样的前导，之后在其上做会话 TLS |
| **Android 主控端** | `apps/android/app/src/main/java/com/nycdesk/app/net/RelayPrelude.kt` | 前导的格式化/解析/拨号（逐字节对齐 native） |
| | `.../net/RelayEndpoint.kt` | 授权参数、过期判定、三类失败（`RelayException`）、回落判据（`RelayPolicy`） |
| | `.../net/SessionClient.kt` `openTransport()` | 唯一的传输分岔点：中继前导 vs 直连；TLS 与 pin 校验一行未改 |
| | `.../MainActivity.kt` `requestRelayGrant()` | 申请授权、`RELAY_REQUIRED` 时回落直连 |

前导协议**不进** `protocol.toml`：它是部署形态的控制面，不是会话消息。把它塞进会话协议
会让"会话"认识部署拓扑；两侧实现各有一份单测互相独立地钉住同一个字符串
（`tests/native/relay_prelude_test.cpp`、`apps/android/app/src/test/.../RelayPreludeTest.kt`）。

## 6. 验证到哪一跳（如实口径）

已验证：

- 前导行的**字节顺序**：先一行明文前导，`PAIRED` 之后的第一个字节是 `0x16`
  （`RelayPreludeTest.dial_sendsPreludeFirstThenTlsClientHello`，假中继逐字节断言）；
- 三类失败的区分（过期 / 不可达 / 拒票）与"过期不拨号"；
- 没有授权时直连路径**一个前导字节都不发**，且 `viaRelay=false`；
- 授权过期**不会**静默回落直连；
- `muxd` 三路分流：明文前导 → 中继、无 SNI 的 TLS → 信令、`nycdesk-tunnel.` SNI → 隧道
  （本地三假后端实测，日志 `route=relay(prelude)` / `route=signaling` / `route=tunnel(sni)`）。

未验证（需要真实部署，属于运维/真机动作）：

- Android 经**真实中继**与真实被控端完成一次端到端会话（生产机尚未部署中继）；
- 中继路径上的 pin 校验端到端（本次只证明 TLS 在 `PAIRED` 之后开始，没有真证书链）；
- `muxd` 在生产机上的实际分流（本次只在本地用假后端验证规则）。

## 7. 部署要点（由运维执行，不在本仓库）

1. 中继进程：`server/signaling/cmd/relay`，`-relay-addr/-relay-port/-relay-secret-env`
   与信令共用同一把 HMAC 密钥（密钥只走环境变量/文件，**不进命令行**）。
2. 中继只监听回环（`127.0.0.1:9444`），公网入口是 8443 上的 `muxd`；
3. `muxd` 必须在解析 TLS 之前先判首字节：`!= 0x16` → 中继后端。顺序不能反——先按 TLS
   解析只会得到"不是 TLS"，把中继流量丢给信令后端，表现是"授权拿到了但连上就被踢"；
4. 信令需要配置 `--relay-addr/--relay-port`（否则 `RelayTo` 回 `RELAY_REQUIRED`，
   客户端按 §4 回落直连）；
5. 被控端用 `--via-relay --via-signaling …` 启动：它不监听本地端口，只等推送的授权。
