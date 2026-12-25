# NYCDesk 中继服务（relay）

独立的 TCP 中继进程：把主控端与被控端**配对**并双向透传字节，用于两端都打不通直连
（NAT / 防火墙）的场景。默认端口 **3002**，默认只监听回环，对外暴露由部署方决定。

```
主控端 ──TCP──┐                        ┌──TCP── 被控端
              ├─► relay (3002) 字节透传 ─┤
              │                        │
       票据鉴权 + 按 session_id 配对
```

## 它做什么 / 不做什么

| 做 | 不做 |
|---|---|
| 校验票据（HMAC-SHA256），一次性、绑会话、绑角色 | **不解析任何业务消息**（不认 `session.input`、不认媒体包头） |
| 按 `session_id` 把 host 位与 viewer 位配对 | 不终止 TLS：会话通道是两端之间的端到端 TLS 1.3 + SPKI pin |
| 双向 `[u32][payload]` 原始字节透传 | 不做鉴权决策以外的策略（不记谁发了什么） |
| 空闲超时、背压上限、连接/字节/拒绝计数 | 不落盘任何会话内容 |

"不解析业务消息"是这个组件能被允许存在的前提：中继即使被完全攻破，也无法伪造一条输入
或改写一帧画面——它连明文都看不到。任何"顺手在这里改一下消息"的需求都应该被拒绝。

## 票据与配对协议

票据由**信令服务器**签发（`server/signaling/internal/relaytoken`），中继只校验。
一次 `signaling.relay(105)` 会给会话两端**各签一张**票（一次性票据共用会让先连的一端
把另一端锁在门外）。票据内容：`session_id` + 两端 device_id + role + 过期时间（默认 60s）
+ nonce。角色取自连接身份（`Device == 会话目标设备` 才是 host），不信客户端自报。

配对前的控制面（一行一消息，之后这条流里只有透传字节）：

```
客户端 → 中继 : NYCDESK-RELAY/1 <role> <session_id> <token>\n
中继 → 客户端 : OK <session_id>\n      鉴权通过，等待对端
                PAIRED\n               对端已到，下面就是纯字节
                ERR <reason>\n         失败（reason 见下），连接随后关闭
```

| reason | 含义 |
|---|---|
| `bad_prelude` | 前导行格式/魔数不对 |
| `bad_token` | 签名不符或票据格式非法（两类刻意合并，避免差分探测） |
| `expired` | 票据过期 |
| `replay` | 票据已被用过（一次性） |
| `session_mismatch` | 票据绑的 session 与连接声称的不一致 |
| `role_mismatch` | 票据角色与连接声称的角色不一致 |
| `role_taken` | 该会话的这一端已有连接在等待配对或使用中（同代票重复出示也归此类） |
| `superseded` | 票据代数落后于本会话已接受的最新授权（见下节） |
| `capacity` | 代数表已满（票据过期记录尚未被清扫回收） |
| `pair_timeout` | 鉴权通过但等不到对端 |
| `shutdown` | 服务正在关闭 |

## 重新授权（断链之后）与代数作废

票据是**一次性**的：断链之后拿旧票重拨必然被 `replay` 拒。恢复会话的唯一路径是回到信令
服务**重新申请一张新票**（新 nonce、新过期时间、同一个 `session_id`），再用新票拨中继。

信令侧每次 `relay(105)` 都会把该会话的中继代数（`relaytoken.Claims.Generation`，线格式
`gen`）加一，两端各拿到一张同代的新票。中继据此维持「一个 `(session_id, role)` 位只有
最新一代作数」：

| 情形 | 中继处置 | 日志 |
|---|---|---|
| 票的代数 **落后**于已接受的最新代数 | 拒，`ERR superseded` | `relay_rejected reason=superseded` |
| 票的代数 **等于或大于**最新代数，且该位已有旧连接 | 接受新票，**关掉旧连接** | `relay_superseded session=… role=…` |
| 同代票的第二次使用 | 拒，`ERR replay`（一次性） | `relay_rejected reason=replay` |
| 新票尚未被出示 | 旧连接**继续可用** | — |

第三、四行是这套机制的口径边界，必须如实理解：**旧票不是在新票签发那一刻作废的**，而是
在**新票第一次被出示**时作废。中继没有回连信令的通道，它看不到"签发"这个事件，只能看到
"出示"。所以旧票的可用窗口 = 「新票已签发」到「新票已出示」之间的那段时间；客户端断链后
是立刻申请、立刻出示，这个窗口在实际部署里是毫秒级。

代数按 **role** 独立比较：host 拿到第 2 代票不会作废 viewer 还在用的第 1 代票（两端各自
重连，节奏不同步，跨角色比较会把"对端比我慢一拍"错杀成"授权失效"）。

`/metrics` 的 `relay_superseded_total` 就是"旧连接被新票顶掉"的次数。它在一次正常重连里
应该 +1；如果持续增长而会话反复断，说明两端在互相踢（同一会话两端拿到了不同代的票却都
在重连），要查信令侧的签发而不是中继。

被控端的"再来一次"不再是一组开关：中继不是模式（2026-12-04，NYCD-145），挂了信令的宿主
**同时**监听本地端口并接受推送来的票，`--serve` 的会话获取循环就是它的重连——一条会话结束
后继续等下一次（直连或中继，先到先得）。`--relay-reauth / --relay-sessions / --relay-wait-ms`
已删除并显式报错退出（2），`--via-relay` 仍被接受但不改变任何行为，免得旧脚本静默跑错。

```bash
# 被控端：固定端口长驻，直连与中继同时可接
nycdesk_host.exe --via-signaling <host:port> --listen 0.0.0.0:9443 --serve

# 主控端：断链后重新申请票并重跑一次完整会话（最多 4 次、总预算 60s）；默认关
nycdesk_client.exe --via-signaling … --relay-reauth --relay-attempts 4
```

主控端不带 `--via-relay` 时按候选可达性自动选传输（见 docs/relay.md §4.1）：候选不可达
就申请中继；`--via-relay` 是想"强制走中继"时才用的。

重连是**换票 + 新会话**，不是透明续传：断链那一刻之前的进度会丢（重放而不是续传）。
只有链路层错误（`IoError`/`Timeout`）会触发重试；`replay`/`superseded`/`expired`、
pin 不匹配、证书非法一律当场失败 —— 把它们扔进重试循环，用户最终看到的会是"连接超时"
而不是真正的原因。

## 背压与内存上限（显式，可核对）

- 每个方向 `QueueDepth`（默认 4）块 × `ChunkSize`（默认 32 KiB）的有界队列，
  **单会话内存上限 = 2 × 4 × 32 KiB = 256 KiB**，与流量大小无关。
- 队列满即**停止读取**（背压传导给 TCP 窗口），绝不扩容。
- 队满且 `WriteTimeout`（默认 5s）内一块都没消化 → 判僵死，断开整对会话并计
  `relay_closed_by_reason_total{reason="stalled"}`。
- 单块写超时（真实 TCP 的表现）同样记 `stalled`；其他写错误记 `write_failed`。
- 配对成功后任一方向 `IdleTimeout`（默认 60s）无字节 → 断开并记 `idle`。
- 代数表最多跟踪 `MaxGenSessions`（默认 4096）个会话；票据过期记录每 `GenSweepInterval`
  （默认 30s）清扫一次，表满且无可回收记录时新连接回 `ERR capacity`。

调整这两个数就是调整"每会话内存上限"：`queue-depth × chunk-size × 2`。

## 运行

```bash
# 密钥只从环境变量或文件读，没有 --secret（命令行会进进程列表与 shell 历史）
export NYCDESK_RELAY_SECRET=$(openssl rand -hex 32)   # 必须与信令服务器一致

go run ./cmd/relay -listen 0.0.0.0:3002 -hook-addr 127.0.0.1:3003
```

信令服务器侧对应配置（密钥走同一把）：

```bash
NYCDESK_RELAY_SECRET=... signaling-windows \
  -listen 0.0.0.0:3000 -tls-cert server.pem -tls-key server.key -require-tls \
  -relay-addr relay.example.com -relay-port 3002 -relay-ttl 60s
```

不配 `-relay-addr/-relay-port` 时信令服务器对 `relay(105)` 回 `RELAY_REQUIRED`，
客户端继续走直连候选——中继是可选能力，不是启动前提。

## 健康检查与指标

`-hook-addr` 打开两个端点：

- `GET /healthz` → JSON：`active_sessions` / `pending_waiters` / `accepted` / `rejected` /
  `sessions` / `bytes_h2v` / `bytes_v2h` / `tokens_used` / `superseded` / `now_ms`
- `GET /metrics` → 文本（Prometheus 文本协议兼容）：
  `relay_conns_accepted_total`、`relay_conns_rejected_total`、
  `relay_rejected_by_reason_total{reason}`、`relay_closed_by_reason_total{reason}`、
  `relay_sessions_total`、`relay_active_sessions`、`relay_pending_waiters`、
  `relay_tokens_used`、`relay_superseded_total`、`relay_bytes_total{direction}`

## 部署

`nycdesk-relay.service` 是 systemd 模板（`User=nycdesk`、`LoadCredential` 注入密钥、
`ProtectSystem=strict` + `NoNewPrivileges`）。它监听 `127.0.0.1:9444` 的**入口分流**形态
（8443 的 muxd 把首字节 != 0x16 的连接转到这里，见 `docs/ingress.md`）；无 muxd 的独立端口
调试部署再把 `-listen` 换成 `0.0.0.0:3002`。把它放在 `/etc/systemd/system/`，密钥放
`/etc/nycdesk/relay.secret`（`0600`、属主 `nycdesk`），然后：

```bash
systemctl daemon-reload && systemctl enable --now nycdesk-relay
```

## 代码位置

Go 实现与票据实现都在信令模块内（`server/signaling/internal/relay`、
`internal/relaytoken`、`cmd/relay`），理由：

1. 票据的**签发**与**校验**必须只有一份实现，分模块就等于把"签名一致"降级成人工约定；
2. 门禁 `cd server/signaling && go test ./...` 能直接覆盖中继的全部单测。

部署形态上它仍是**独立进程、独立端口、独立 systemd unit**，与信令服务没有进程内耦合。
