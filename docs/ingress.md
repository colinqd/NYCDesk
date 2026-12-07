# 入口分流器（muxd）：8443 上一个端口同时承载信令、会话隧道与中继

这个进程是公网入口的第一跳。它**只搬字节**：不终止 TLS、不解析会话协议、不读中继票据，
因此它看得见的是"谁的连接、走了哪条后端、多久"，看不见任何会话内容。

```
                 ┌─ 首字节 != 0x16 ───────────────► 中继       127.0.0.1:9444
主控端/被控端 ──► 8443 (muxd) ─┼─ TLS 且 SNI 前缀命中 ─────────► 会话隧道   127.0.0.1:9477
                 └─ 其余 TLS ────────────────────► 信令       127.0.0.1:9443
```

## 1. 为什么它在仓库里

2026-12-04 之前的线上 8443 是一个叫 `muxd` 的静态 Go 二进制，而**仓库里没有它的源码**：
它不可从仓库重建，也没有中继入口，于是中继服务（`server/signaling/cmd/relay`）虽然写好了、
单元文件也有，却永远挂不上去。表现是：手机在蜂窝网络下拿到被控端的局域网候选地址，
直连必然超时，而服务端日志里只有 `relay=off`。

现在它是 `server/ingress`：同一组参数（`-listen/-signaling/-tunnel/-sni-prefix`）加一个
`-relay`，同一套分流规则，同一种日志口味（`route=…`）。**线上行为必须与旧二进制一致**，
唯一的变化是中继那一支终于有人接。

## 2. 分流规则与顺序（不可调换）

| 判据 | 去向 | 为什么是这个顺序 |
|---|---|---|
| 首字节 `!= 0x16` | 中继 | 中继前导是明文一行 `NYCDESK-RELAY/1 …`，首字节 `'N'`（0x4E）；TLS 记录的 content type 恒为 `0x16`。一个字节就能分开，且判别方不需要解析任何东西 |
| 首字节 `== 0x16` 且 SNI 以 `-sni-prefix` 开头 | 会话隧道 | 隧道是 TLS，只能靠 SNI 区分 |
| 其余 TLS（含无 SNI、hello 解析失败） | 信令 | 信令后端有自己的 TLS 栈，会给出准确的错误；在入口断掉只会让下游少一行原因 |

**顺序反了的代价**（`docs/relay.md` §7 已写过）：先按 TLS 解析会把中继流量判成"不是 TLS"，
丢给信令后端，表现是"授权拿到了、连上就被踢"——看起来像票据问题，实际是入口分流错了。

入口把**已经读走的分流字节原样写回后端**（`Decision.Head`）。少了这一段，后端看到的
ClientHello/前导就缺一个开头，表现为"协议不对"，而真正的原因是入口。

## 3. 部署（运维执行，10 条命令）

前提：`/opt/nycdesk/` 下已有 `signaling` 与 `tunnel` 两个后端在跑（`ss -ltnp` 能看到
`9443` 与 `9477`）。本文按 Ubuntu 22.04/24.04 + systemd 写。

### 3.1 构建（打包机）

```bash
cd server/ingress
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath -buildvcs=false \
  -ldflags '-s -w' -o muxd-linux-amd64 ./cmd/muxd
sha256sum muxd-linux-amd64          # 记下来，装完要对
```

> arch 按目标机取（`uname -m`）。arm64 就是 `GOARCH=arm64`。

### 3.2 传包与落位（服务器）

```bash
scp -i "$KEY" muxd-linux-amd64 "$SSH_USER@$HOST:/tmp/muxd-linux-amd64"
ssh -i "$KEY" "$SSH_USER@$HOST" 'sha256sum /tmp/muxd-linux-amd64'   # 与 3.1 一致
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'sudo install -m 0755 /tmp/muxd-linux-amd64 /opt/nycdesk/muxd && ls -l /opt/nycdesk/muxd'
# 升级产物目录（单元里的 -upgrade-dir；不存在时入口照常启动，/upgrade/* 返回 404）
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'sudo install -d -m 0750 -o root -g nycdesk /var/lib/nycdesk/upgrade'
```

`-upgrade-dir` 让入口直接托管 `/upgrade/<file>`（只允许 GET、防目录穿越与符号链接逃逸、
`manifest.json` 带 `no-store`）。契约与发布步骤见 `docs/signaling-upgrade.md` §0。

### 3.3 单元

先把**现有**单元拷下来存档（回滚要用），再装新单元（`server/ingress/nycdesk-muxd.service`）：

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo cp /etc/systemd/system/nycdesk-muxd.service /root/nycdesk-muxd.service.bak 2>/dev/null || true; \
  sudo systemctl cat nycdesk-muxd 2>/dev/null | head -40'
scp -i "$KEY" server/ingress/nycdesk-muxd.service "$SSH_USER@$HOST:/tmp/"
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'sudo install -m 0644 /tmp/nycdesk-muxd.service /etc/systemd/system/nycdesk-muxd.service && \
   sudo systemctl daemon-reload && sudo systemctl restart nycdesk-muxd && \
   sleep 1 && systemctl is-active nycdesk-muxd'
```

预期：`active`，且 `journalctl -u nycdesk-muxd -n 5` 里有一行

```
event=muxd_ready listen=0.0.0.0:8443 signaling=127.0.0.1:9443 tunnel=127.0.0.1:9477 relay=127.0.0.1:9444 sni_prefix="nycdesk-tunnel."
```

`relay=off` = 中继没配（那只说明你装的是不带 `-relay` 的单元，中继仍然挂不上去）。

### 3.4 中继（127.0.0.1:9444）

```bash
# 密钥只生成一次；丢了/换了 = 所有票据作废（会话当场失效，客户端会重新申请）
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo install -d -m 0755 -o root -g root /etc/nycdesk && \
  if [ ! -f /etc/nycdesk/relay.secret ]; then \
    sudo sh -c "umask 077; openssl rand -hex 32 > /etc/nycdesk/relay.secret"; fi && \
  sudo chown nycdesk:nycdesk /etc/nycdesk/relay.secret && sudo chmod 0600 /etc/nycdesk/relay.secret && \
  sudo ls -l /etc/nycdesk/relay.secret'
```

预期：`-rw------- 1 nycdesk nycdesk`（密钥位只有 32 字节 hex × 2 = 64 个字符）。

构建与安装中继二进制 + 单元：

```bash
cd server/signaling
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath -buildvcs=false \
  -ldflags '-s -w' -o nycdesk-relay ./cmd/relay
scp -i "$KEY" nycdesk-relay "$SSH_USER@$HOST:/tmp/"
scp -i "$KEY" ../relay/nycdesk-relay.service "$SSH_USER@$HOST:/tmp/"
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'sudo install -m 0755 /tmp/nycdesk-relay /usr/local/bin/nycdesk-relay && \
   sudo install -m 0644 /tmp/nycdesk-relay.service /etc/systemd/system/ && \
   sudo systemctl daemon-reload && sudo systemctl enable --now nycdesk-relay && \
   systemctl is-active nycdesk-relay'
```

预期：`active`，`journalctl -u nycdesk-relay -n 3` 里有
`event=relay_ready listen=0.0.0.0:3002 …`。**注意单元里的 `-listen`**：经入口分流时必须
改成 `127.0.0.1:9444`（只回环），公网只留 8443 一个口。单元文件里那一行是 `0.0.0.0:3002`
（独立端口的部署形态），两种形态二选一，见 `docs/relay.md` §8。

### 3.5 信令打开中继（两个地址，别混）

信令要在启动时就知道"中继在哪"，否则 `signaling.relay(105)` 一律回 `RELAY_REQUIRED`，
客户端按设计回落直连（于是蜂窝网络下仍然是那条 6 秒超时）。

这一段有一个**踩过一次的坑**（2026-12-05，生产部署），必须先分清两个地址：

| 地址 | 属于谁 | 经 8443 入口部署时的值 | 说明 |
|---|---|---|---|
| **绑定地址** | `nycdesk-relay.service` 的 `-listen` | `127.0.0.1:9444` | 中继只监听回环，公网只留 8443 |
| **下发地址** | 信令的 `--relay-addr` / `--relay-port` | **公网入口** `<公网IP或域名>:8443` | 信令把这一对**发**给会话两端去拨 |

把它们写成一样（`--relay-addr 127.0.0.1 --relay-port 9444`）时，客户端会去拨**自己的**回环，
现场红字是：

```
relay_dial=failed phase=tcp peer=127.0.0.1:9444
中继建链失败（Timeout）
```

中继前导是明文 `NYCDESK-RELAY/1 …`，首字节 `'N'` 不是 `0x16`，入口据此把它分流到
`127.0.0.1:9444`——所以**客户端拨的必须是入口（8443）**，不是中继自己。

`install-signaling.sh` 直接支持这一段，**不要手改线上单元**（手改会在下次安装时被模板静默覆盖，
而"放行/中继被悄悄关掉"比没开更难查）：

```bash
# 把部署包里的 install-signaling.sh 连同证书一起拷过去后，带 --relay-* 重跑一次安装：
#   --relay-addr/--relay-port  下发地址 = 公网入口（不是 relay 的 -listen！）
#   --relay-secret-file        密钥来源，默认 /etc/nycdesk/relay.secret（与 relay 单元同一份）
#   --relay-secret-env         变量名，默认 NYCDESK_RELAY_SECRET
# 把 100.27.204.28 换成这台机器的公网地址（或解析到它的域名），8443 换成入口端口。
sudo bash install-signaling.sh --cert /tmp/cert.pem --key /tmp/key.pem \
  --relay-addr 100.27.204.28 --relay-port 8443
```

脚本会据此渲染出两行，并且**密钥不进单元、不进命令行**：

```
EnvironmentFile=-/opt/nycdesk/signaling/relay.env     # 0640 root:nycdesk，内容是 NAME=<64 hex>
ExecStart=... -relay-addr 100.27.204.28 -relay-port 8443 -relay-secret-env NYCDESK_RELAY_SECRET
```

不带 `--relay-*` 时这两行是空的，渲染出来的单元与旧部署逐字节相同（不会因为升级脚本而
被动打开中继）；只给 `--relay-addr` 或只给 `--relay-port` 会直接 FAIL 退出 2；
密钥文件不存在也会 FAIL（中继与信令必须用**同一份**密钥，各自生成一份就是两把密钥）。

**独立端口形态**（中继自己开公网端口、不经入口，见 `docs/relay.md` §7）则两个地址都指向中继：
relay 单元 `-listen 0.0.0.0:3002`，信令 `--relay-addr <公网IP> --relay-port 3002`。两种形态二选一。

证据是重启日志里那一行（**地址是下发地址**，不是中继的监听地址）：

```
relay=100.27.204.28:8443 ttl=1m0s secret_fp=<8 hex>
```

`secret_fp` 是密钥 SHA-256 的前 4 字节。**中继与信令两侧的 fp 必须相同**——不同就是两把
密钥，票据表里表现为客户端拿到票后中继回 `ERR bad_token`。

启动期护栏：`--relay-addr` 是回环地址时，信令会多打一行

```
relay_advertise_loopback addr=127.0.0.1 port=9444 说明=…应按上表给公网入口…
```

它**不阻断启动**（同机联调时回环是对的），但经入口部署时看到这一行就是配错了。

### 3.6 冒烟（三步，全在服务器本机跑）

```bash
# ① 入口把明文前导真的分流到了中继（假票也应有回应）
ssh -i "$KEY" "$SSH_USER@$HOST" 'printf "NYCDESK-RELAY/1 viewer smokesess x\n" | \
  timeout 3 nc 127.0.0.1 8443 | head -1'
# 预期：ERR bad_token（票是假的）——关键是**有回应**；
#       回 0 字节 = 分流没生效（还在旧二进制上、或 -relay 没配）。

# ② 两侧密钥指纹一致（不一致 = 两把密钥 = 客户端拿到票后中继回 bad_token）
ssh -i "$KEY" "$SSH_USER@$HOST" 'journalctl -u nycdesk-signaling -n 20 | grep -o "secret_fp=[0-9a-f]*" | tail -1; \
  journalctl -u nycdesk-relay -n 20 | grep -o "secret_fp=[0-9a-f]*" | tail -1'
# 预期：两行 fp 相同；其中信令那行的地址必须是**公网入口**（relay=<公网IP>:8443）。

# ③ 真会话经中继（仓库里的客户端在本机跑，需要一台被控端在线）
#    nycdesk_client --via-signaling <公网入口>:8443 --code <码> --tls-pin <CA pin> --via-relay
# 预期客户端：pairing_ok … → relay_grant role=viewer … → srp_ok → 会话跑完
#   并在日志里出现 session_link=relay 与 relay_prelude=pairing_done
# 预期服务端：
#   journalctl -u nycdesk-muxd   | grep "route=relay"          # 入口把两条连接送去了中继
#   journalctl -u nycdesk-relay  | grep "event=relay_paired"   # 中继把两端接上了
```

## 4. 回滚

入口回滚**不影响已经在跑的会话**以外的一切（重启会断掉当前的长连接，两端各自会看到 EOF）：

```bash
# 单元回滚（3.3 存过档）
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo cp /root/nycdesk-muxd.service.bak /etc/systemd/system/nycdesk-muxd.service && \
  sudo systemctl daemon-reload && sudo systemctl restart nycdesk-muxd && systemctl is-active nycdesk-muxd'
# 中继回滚
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo systemctl disable --now nycdesk-relay'
# 信令回滚：不带 --relay-* 重跑一次 install-signaling.sh（模板渲染会把那两行渲染成空），
# 重启后启动日志回到 relay=off（客户端回落直连）。手改单元会在下次安装时被覆盖，别手改。
```

回滚后的口径：**中继关掉 = 蜂窝网络下连不上**（这就是 2026-12-04 之前的状态）。
关中继之前先确认这不是你想要的。

## 5. 验证到哪一跳（如实口径）

已验证（本机，`server/ingress` 单测 + 本地三后端）：

- 首字节判定与 SNI 解析（含跨 TLS 记录分片、无 SNI、真 `crypto/tls` hello）；
- 三条路由都真的到达各自后端，且**分流读走的字节原样先写回后端**；
- 无 `-relay` 时中继流量被入口拒并留 `reason=backend_unconfigured`（不送信令）；
- `route=signaling|tunnel|relay` 三行日志都打出来了。

已验证（2026-12-05，生产服务器，由运维执行）：换掉线上旧 `muxd` 后经 8443 的真实流量走通
——中继会话 `session_link=relay`、入口 `event=muxd_ready … relay=127.0.0.1:9444`、
`printf 'NYCDESK-RELAY/1 viewer x y\n' | nc 127.0.0.1 8443` 回 `ERR bad_token`（§3.6 ①）。

未验证：

- 旧二进制的**其它**行为（例如它对无 SNI 的 TLS 怎么处理，只能从日志里比对）；
- 云安全组/防火墙：本文不新增端口，8443 已在用；中继在回环上，不需要放行。
