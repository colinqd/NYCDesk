# 信令服务器部署与运维 runbook（Ubuntu 22.04 / 24.04）

面向一台**已有其它服务在跑**的 Ubuntu 22 服务器。目标：把 `server/signaling` 以
systemd 服务形态装上去（非 root 专用用户、只读根文件系统、TLS 1.3 优先 / Win10 回退 1.2（强套件 + pin）），
可重复安装、可卸载、可回滚，并且**不碰 SSH、不关防火墙**。

配套文档：

- 证书体系（自签 / Let's Encrypt / step-ca）与轮换应急：见下文与 `tools/pki/`（原证书体系与轮换文档已随 2026-12-24 过期文档清理删除）
- 端点配置字段与三端校验：见 `pki/manifest.json` 与客户端校验代码（原端点配置文档已随 2026-12-24 过期文档清理删除）

## 0. 角色与本机准备

| 角色 | 做什么 | 需要什么 |
|---|---|---|
| 打包机 | 构建二进制、生成证书、打部署包、跑 predeploy 自检 | Go、openssl、git |
| 服务器 | 只负责安装与运行 | Ubuntu 22.04 或 24.04、systemd（≥249）、openssl、curl |
| 客户端 | 用 `endpoint.json` 的 host/port/pins 连接 | pin 带外分发 |

Windows 打包机上本文命令按 Git Bash 写：SSH 私钥用 `/d/llmkey.pem`，
仓库在 `D:\MyProg\NYCDesk`（各线程工作树在 `~/.capy/worktrees/<jam>/repo`）。

```bash
# 变量（下文都按这组名字引用；换成实际值）
export HOST=203.0.113.10            # 或 signal.example.com
export SSH_USER=ubuntu
export KEY=/d/llmkey.pem
export PORT=8443
```

## 1. 打包（阶段 A，已在开发机完成）

```bash
bash tools/deploy/aws-ubuntu22/build-deploy.sh
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh \
     --hosts "$HOST,127.0.0.1,localhost" --port "$PORT" --publish-repo
bash dist/signaling-deploy/predeploy-check.sh --port "$PORT" --host "$HOST"
```

`gen-server-cert.sh` 会把 **pin**、**叶子 pin**、**证书有效期**、**manifest key_id** 打在最后。
把 pin 记下来：它就是下面交付报告里要写的那条。

`--publish-repo` 把客户端要内置的两份公开物同步进仓库：`pki/manifest.json`（签名端点配置）与
`pki/manifest-pub.pem`（验签公钥）。**签名私钥永远不进仓库**：当前权威位置是
`D:\CapyData\keys\pin-manifest\`（本机开发机的离线目录），
脚本的 `SECRETS_DIR` 环境变量可指到那里：`SECRETS_DIR=/d/CapyData/keys/pin-manifest`。
`predeploy-check.sh` 会断言「仓库 pki/manifest.json = 部署包 pki/manifest.json」，
两边分叉就报红——分叉的表现是客户端全员 `TLS_PIN_MISMATCH`。
重签后别忘了同步两份 asset（`apps/android/app/src/main/assets/endpoint.manifest.json`、
`apps/desktop_ui/assets/manifest/endpoint.manifest.json`）。

> manifest 与 pin 的关系、轮换规则、私钥现状（过渡期在本机，目标是离线介质）见 `pki/manifest.json` 与 `tools/pki/`。

> ⚠ 证书里的 SAN 必须包含客户端实际用来连接的地址。用 IP 直连就必须 `--hosts <IP>,127.0.0.1,localhost`；
> 之后换域名 = 重新签发 = **pin 变化** = 所有客户端更新 `endpoint.json`。

## 2. 拿到 IP 后的 12 条命令（逐条照做即可交付）

每条都给了**预期输出**。任何一条不符合预期就停下来查 §8，不要继续往下装。

### ① 确认目标机身份

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'lsb_release -ds; uname -srm; systemctl --version | head -1'
```

预期：`Ubuntu 22.04.x LTS` 或 `24.04.x LTS` / `Linux 5.x|7.x x86_64`（或 `aarch64`）/ `systemd 249+`。
（首次实际部署验证在 **Ubuntu 24.04.5 / systemd 255 / x86_64** 上完成。）
架构与部署包里的 `signaling-linux-amd64|arm64` 必须对应。

### ② 传包（不在 /tmp 里跑）

```bash
scp -i "$KEY" -r dist/signaling-deploy "$SSH_USER@$HOST:/tmp/"
```

预期：逐文件传输完成，无 `Permission denied`。

### ③ 落位到 /opt

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'sudo mkdir -p /opt && sudo rm -rf /opt/signaling-deploy && sudo mv /tmp/signaling-deploy /opt/ && ls /opt/signaling-deploy'
```

预期：`README.md  SHA256SUMS  VERSION  bin  connect-qr.py  endpoint.json  healthcheck.sh  install-signaling.sh  native_path.sh  pki  predeploy-check.sh  smoke-client.ps1  systemd  tls`

### ④ 校验包完整性

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'cd /opt/signaling-deploy && sha256sum -c SHA256SUMS | tail -3'
```

预期：最后几行都是 `OK`，没有任何 `FAILED`。

### ⑤ 目标机上再跑一次 predeploy 自检（端口占用只有这里准）

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'cd /opt/signaling-deploy && bash predeploy-check.sh --port 8443 --host <信令地址>'
```

预期：`predeploy-check: PASS（N 项通过）`，其中必须包含
`PASS 端口空闲`、`PASS ca.pem 确实签发了 cert.pem 的叶子`、`PASS endpoint.json 的 pins 与 server.pin 一致`、
`PASS 生产 signtool 二进制无 devcert 字符串`。

### ⑥ 安装

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'cd /opt/signaling-deploy && sudo bash install-signaling.sh <信令地址> 8443 --production \
     --cert tls/server.pem --key tls/server.key --ca tls/ca.pem'
```

预期（脚本自己做完三段自检才返回 0）：

```
healthz: {"devices":0,"sessions":0,"status":"ok"}
启动日志 pin 核对通过: <64 hex>
signtool ping 通过（TLS 1.3 + 签发 CA 校验 + pin）
安装完成。
  服务: systemctl status nycdesk-signaling
  端口: TCP 8443（同时需在云安全组放行）
  签发 CA pin: <64 hex>   （客户端 pins；续期换叶子时它不变）

== 发这个给客户端 ==
  服务器串:  signal.example.com:8443     （host 取自本次安装的主机名，port 取自单元的 -listen）
  连接串:    <配对码>@signal.example.com:8443
  二维码（内容 = signal.example.com:8443）：
    ▀▄▀▀▄ …
```

最后那段「发这个给客户端」是什么、该发给谁、`--print-connect` 怎么重新打印，见 §13。

### ⑦ 单元状态

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'systemctl is-enabled nycdesk-signaling; systemctl is-active nycdesk-signaling'
```

预期：`enabled` 与 `active` 两行。

### ⑧ 健康检查

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo /opt/nycdesk/signaling/bin/healthcheck.sh'
```

预期：最后一行 `healthcheck: PASS（N 项通过）`（可能有 WARN，但不能有 FAIL）。
若出现 `TLS 被安全策略拒绝`，退出码是 3，属于证书/pin 问题，不是网络问题。

### ⑨ 端口与进程

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo ss -ltnp | grep -E ":(8443|8444)\b"'
```

预期：两行都是 `users:(("signaling-linux",pid=...,fd=...))`，属主 `nycdesk`。
不应出现 `0.0.0.0:22` 的改动，也不应出现别的进程占用 8443/8444。

> 若 8443 前面还有一层 `muxd`（中继与信令共用 8443 的部署形态），那么信令应改成只监听
> 回环、由 `muxd` 转发，预期里会多一个中继进程（`127.0.0.1:9444`）。分流规则与信任边界
> 见 `server/relay/README.md` 与 `server/ingress/`。

### ⑩ 日志（journald，不落文件）

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo journalctl -u nycdesk-signaling -n 20 --no-pager'
```

预期包含：`ready=0.0.0.0:8443`、`identity_store=/var/lib/nycdesk/signaling/device_identities.json entries=0`、
`relay=off`、`tls_pin=<64 hex>`（与 ⑥ 打印的一致）。

### ⑪ 防火墙：只开信令端口，不动 SSH

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo ufw status verbose || echo "ufw 未安装/未启用"'
```

预期：若 ufw 启用，应有 `8443/tcp ALLOW`（脚本自动加的），且 **22/tcp 仍在**。
云安全组（AWS SG / 阿里云安全组）必须在控制台单独放行 `TCP 8443`——
那一层脚本管不到，这是唯一需要人在网页上点一下的动作。**不要**为了排障去 disable 防火墙。

### ⑫ 幂等复跑（证明升级不会无谓重启）

```bash
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'cd /opt/signaling-deploy && sudo bash install-signaling.sh <信令地址> 8443 --production \
     --cert tls/server.pem --key tls/server.key --ca tls/ca.pem' | grep -E '无变化|安装完成|pin'
```

预期：`systemd 单元无变化`、`安装内容无变化：保持现有进程`、`安装完成`。
（服务没有重启，pin 与 ⑥ 相同。）

### ⑬ 客户端冒烟（Windows 打包机 / 开发机）

脚本：`tools/deploy/aws-ubuntu22/smoke-client.ps1`（部署包里也带一份）。它起真实的
`nycdesk_host.exe` + `nycdesk_client.exe`，经信令服务配对、建立会话、收若干帧视频。

```bash
# 本机对 WSL 的实例做冒烟（证书 SAN 里有 127.0.0.1）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/deploy/aws-ubuntu22/smoke-client.ps1 `
  -SignalHost 127.0.0.1 -SignalPort 8443 -PinHex <⑥ 的 pin> `
  -BinDir D:\MyProg\NYCDesk\build\win_media `
  -WorkDir build/e2e/deploy-smoke

# 对真实服务器（把 host 换成交付地址，证书 SAN 必须覆盖它）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/deploy/aws-ubuntu22/smoke-client.ps1 `
  -SignalHost signal.example.com -SignalPort 8443 -PinHex <pin>
```

预期通过项：`host register`、`会话通道 TLS 身份已建立（session_tls=on）`、`client lookup`、
`signaling connect`、`信令通道记录 tls_version=1.3（客户端/宿主；Win10 主控端为 tls_version=1.2-legacy）`、
`client 收到视频帧并解码`。

四个已知坑（都实测过，脚本已内置对应开关）：

1. **WSL2 的 localhost 转发不总是可用**：Windows 侧连 `127.0.0.1:<port>` 可能
   `connectex: actively refused`，而 `wsl hostname -I` 拿到的 IP 能连。用 `-SignalHost <WSL IP>`，
   并且证书 SAN 必须包含它（`gen-server-cert.sh --hosts <WSL IP>,127.0.0.1,localhost`）。
   从 WSL 里用 interop 启动脚本（`powershell.exe -File ...`）可以让 VM 在整轮冒烟期间保持运行。
2. **旧客户端二进制钉的是叶子**：2026-11-27 之前构建的 `nycdesk_client.exe` 钉叶子证书，
   之后（D-053）钉签发 CA。拿旧二进制做回归时用 `-ClientPinHex <server-leaf.pin>`；
   两边都是同一条链上的合法 pin，但值不同。新构建应当两边都用 CA pin。
3. **宿主端口被占**：开发机上常有另一个 host/桌面端占着固定端口，表现为 host
   `监听失败（IoError）`。脚本默认 `-HostPort 0`，在 47800..47999 里 bind 一次再释放来挑端口
   （只看 netstat 不够：Windows 的 Hyper-V 排除端口段里 bind 会失败，而 netstat 看不到占用者）。
4. **本机 Schannel 拒绝 PFX 会话身份**（`AcquireCredentialsHandle 0x8009030D`，ECDSA 与 RSA 都试过）：
   宿主因此无法建立会话通道的 TLS 身份。可用 `-SessionPfx <file.pfx>` 顶替进程内自签，
   但在这类**机器级限制**下 PFX 同样会被拒；此时 `session_tls=on` 只能证明身份已加载，
   握手要到另一台机器（或 Linux 侧 OpenSSL 栈）上验。生成 PFX：
   `openssl req -x509 -newkey rsa:2048 -nodes -keyout s.key -out s.pem -days 825 -subj "/CN=nycdesk-session-host" -addext "keyUsage=digitalSignature,keyEncipherment" -addext "extendedKeyUsage=serverAuth" && openssl pkcs12 -export -out s.pfx -inkey s.key -in s.pem -passout pass:`

> 冒烟证明的是"这套部署能被真实客户端用"。会话通道的两端都在客户端机器上，
> 与服务端部署无关；服务端这边要看的证据是 ⑥（装完自检）与 ⑧（healthcheck）。

## 3. 安装做了什么（可核对）

| 动作 | 位置 |
|---|---|
| 建系统用户 | `nycdesk`（`--system --no-create-home --shell /usr/sbin/nologin`） |
| 二进制 | `/opt/nycdesk/signaling/bin/signaling-linux-<arch>`、`signtool`、`healthcheck.sh` |
| 证书 | `/opt/nycdesk/signaling/tls/{server.pem,server.key,ca.pem,server.pin,server-leaf.pin}`，`server.pem`/`server.key` 为 **0600 root:nycdesk**（服务用户直接读不到） |
| 证书的运行时副本 | systemd `LoadCredential=server.pem/server.key`：进程从 `$CREDENTIALS_DIRECTORY` 读一份只属于本服务的只读副本（私有 tmpfs） |
| identity store | `/var/lib/nycdesk/signaling/device_identities.json`（`StateDirectory`） |
| 单元 | `/etc/systemd/system/nycdesk-signaling.service`（由包内模板渲染） |
| 日志 | journald，`journalctl -u nycdesk-signaling` |
| ufw | 仅在 ufw 已启用时追加 `allow 8443/tcp`，从不 disable |

单元硬化项（`predeploy-check.sh` 会逐条断言）：`User=nycdesk`、`Restart=always` + `RestartSec=2s`、
`LimitNOFILE=65535`、`NoNewPrivileges=yes`、`ProtectSystem=strict`、
`ReadWritePaths=/opt/nycdesk/signaling/tls /var/lib/nycdesk/signaling`、
`ProtectHome=yes`、`PrivateTmp=yes`、`RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX`。
端口 < 1024 时额外授予 `CAP_NET_BIND_SERVICE`（只授绑定能力，不用 root 跑进程）。

### TLS 版本策略（1.3 优先，Win10 回退 1.2）

单元里的 `-tls-min 1.2` 不是「降到 1.2」，而是「允许 Win10 客户端用 1.2 连上」：

- **服务端**：Go 信令服务同时支持 TLS 1.3 与 1.2，协商时优先 1.3；Win11 / Go `signtool`
  照常走 1.3（启动日志 `min=1.2`，每条连接日志 `tls_session ... ver=1.3`）。1.0/1.1 仍被拒绝。
- **Windows 客户端**：Win11（build >= 22000）走 1.3-only 凭据；Win10 及更早（build < 22000，
  含 1809 与 22H2）的 Schannel 没有可用的 TLS 1.3，直接走 1.2-legacy 凭据
  （`SCHANNEL_CRED` + `SP_PROT_TLS1_2_CLIENT` + `SCH_USE_STRONG_CRYPTO`）。
- **两条路径共用同一套 SPKI pin 校验**（信令钉签发 CA、会话钉叶子），握手后都复核协商版本；
  1.3 路径拒绝任何降级，不存在明文回退。Win10 客户端日志里的版本是 `tls=1.2-legacy`。
- 为什么不能把单元写回 `-tls-min 1.3`：Win10 22H2 的 ClientHello 只报 1.2/1.1/1.0，服务端会回
  `tls_handshake code=TLS_VERSION_REJECTED detail="tls: client offered only unsupported versions: [303 302 301]"`，
  主控端表现为「连不上信令服务器」（NYCD-427）。

## 4. 升级（二进制或配置变化）

```bash
scp -i "$KEY" -r dist/signaling-deploy/* "$SSH_USER@$HOST:/opt/signaling-deploy/"
ssh -i "$KEY" "$SSH_USER@$HOST" \
  'cd /opt/signaling-deploy && sudo bash install-signaling.sh <信令地址> 8443 --production \
     --cert tls/server.pem --key tls/server.key --ca tls/ca.pem'
```

只有「二进制 / 证书 / 单元」内容变了才重启；没变就保持进程。
会话是长连接，重启会断掉所有在线会话——**不要**用"多跑一次装脚本"来确保生效。

### 4.1 远程升级（签名清单 + `nycdesk-upgrade`）

契约、清单格式、退出码与手机端判定见 `docs/signaling-upgrade.md`。线上已经用带版本号的
部署包重装过（三个服务都报 `0.4.0`），所以下面这套现在可以直接跑。

**第一次上线的顺序（照做）**：

```bash
# 1) 发布目录：**信令**单元已带 -upgrade-dir /var/lib/nycdesk/upgrade（入口 muxd 不托管：
#    它不终止 TLS，挂上去只能发明文清单）
sudo install -d -m 0750 -o root -g nycdesk /var/lib/nycdesk/upgrade
#    注意：重装信令**不会**清空这个目录（install-signaling.sh 只 install -d），
#    也不会自动更新里面的清单/产物 —— 发布永远只是"往目录里放文件"。
# 2) 打包机上出包（tarball + 签名清单 + 自验）
bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh --package dist/signaling-deploy \
  --version <VERSION> --base-url https://<入口地址>/upgrade --min-from <当前线上版本> \
  --key /secure/nycd-upgrade-2026a.key --key-id nycd-upgrade-2026a
# 3) 把 manifest.json 与 tar.gz 放进发布目录
scp -i "$KEY" dist/upgrade/manifest.json dist/upgrade/*.tar.gz "$SSH_USER@$HOST:/tmp/upgrade/"
ssh -i "$KEY" "$SSH_USER@$HOST" 'sudo install -m 0644 /tmp/upgrade/* /var/lib/nycdesk/upgrade/'
# 4) 服务器上只读检查：0 或 10 才是对的
sudo /opt/nycdesk/signaling/bin/nycdesk-upgrade --check \
  --manifest https://<入口地址>/upgrade/manifest.json \
  --pub /opt/nycdesk/signaling/pki/upgrade-pub.pem --key-id nycd-upgrade-2026a \
  --ca /opt/nycdesk/signaling/tls/ca.pem
# 4b) 预演（零副作用）：先看要换哪些文件、要重启哪些单元；0/10 与 --check 同义
sudo /opt/nycdesk/signaling/bin/nycdesk-upgrade --apply --dry-run --manifest … --pub … --key-id … --ca …
# 5) 人执行升级（会重启服务、断开在线会话）
sudo /opt/nycdesk/signaling/bin/nycdesk-upgrade --apply --manifest … --pub … --key-id …
```

退出码：0 已最新/成功，10 有新版（`--check`），1 网络/本机 IO，2 参数，3 清单/策略拒绝，
**4 升级失败但已回滚**（旧版本健康，可看日志后重试），**5 回滚失败或回滚后仍不健康**
（立刻人工），**6 有未完成升级**（先 `--recover`），
**7 产物包本身不可用**（tarball 与清单不符 / 解包失败 / 包内 `SHA256SUMS` 对不上；
线上文件一个没换、单元一次没重启，处置是重新发布）。

半升级态（断电/被 kill）：`--check` 与 `--apply` 都会报 6 并打印 `PENDING`；处置只有
`sudo nycdesk-upgrade --recover`（把文件放回旧版本并重启）或人工核对。

无人值守定时升级**未启用**：本批不带 systemd timer 单元。启用它等于授权自动重启，
而重启会断掉所有在线会话，这件事必须由运维显式决定（见 `docs/signaling-upgrade.md` §2.5）。

**部署形态的坑：drop-in 覆盖了 `ExecStart`（2026-12-07 线上实测）。**

`/etc/systemd/system/nycdesk-signaling.service.d/` 下如果有 `override.conf` / `relay.conf`
这类站点自建 drop-in，它们常用「`ExecStart=` 空值 + 整行重写」的方式叠加参数：

```ini
[Service]
ExecStart=
ExecStart=/opt/nycdesk/signaling/bin/signaling-linux -listen 0.0.0.0:8443 ... -relay-addr 127.0.0.1
```

systemd 的语义是「最后一次赋值生效」：空值那一行把模板里的**整条** ExecStart 清掉，
于是模板里带着的 `-upgrade-dir /var/lib/nycdesk/upgrade` 在线上**根本不存在** ——
安装与重启都"成功"，日志里没有 `upgrade_dir=`，`/upgrade/` 404，而仓库里每个 grep 都显示参数在。

规则：

1. 装完/改单元后问 systemd 本身，别 grep 模板：
   `systemctl show -p ExecStart --value nycdesk-signaling | grep -o -- '-upgrade-dir [^ ;]*'`
2. `install-signaling.sh` 与 `predeploy-check.sh` 已内置这条校验（共用 `unit-effective.sh`）：
   生效配置缺 `-upgrade-dir` 时安装**中止**（此时服务还没重启，旧进程仍在跑），并列出你那份 drop-in 的路径。
3. 自建 drop-in 的站点：**升级参数要同步进那条 drop-in**（`-upgrade-dir /var/lib/nycdesk/upgrade`）。
   只改模板没用 —— 下次装包会把模板渲染回单元，drop-in 照旧顶掉整行。
4. 中继同理：`install-signaling.sh` 带 `--relay-addr/--relay-port` 时会校验生效配置里有这两个参数。


## 5. 续期（同 CA 换叶子，pin 不变）

1. 在签发机上用同一张 CA 签新叶子（step-ca / `tools/pki/issue-leaf.sh`），或对 devcert 方案重签
   （注意：devcert 没有 CA 私钥，重签 = 换 CA = 换 pin）。
2. 把新的 `server.pem`（叶子+CA）、`server.key` 放进部署包 `tls/`，`server.pin` 若 CA 未变应保持不变。
3. 重跑安装脚本 → 只有证书变了才重启。
4. 验证：`healthcheck.sh` 必须 `PASS`，且 `启动日志 pin 与 server.pin 一致`。
5. 客户端**不需要**任何动作（pin 没变）。

## 6. 换签发 CA（pin 变化）

```bash
# 1) 打包机：重新生成（--force 是显式确认"pin 要换"）
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh --hosts "$HOST,127.0.0.1,localhost" --port "$PORT" --force
# 2) 记下新 pin 与新 endpoint.json
# 3) 服务器：重装
# 4) 客户端：把新的 host/port/pins 一起下发（不能只改一半）
```

切换窗口内旧客户端会 `TLS_PIN_MISMATCH`（这是设计：失败要显式，不能静默降级）。
若必须平滑过渡，客户端 `pins` 支持多条：把新旧两个 CA pin 都放进去，切换完再删旧的。

## 7. 回滚

- **二进制回滚**：把上一版部署包（同一个 `tls/`）覆盖到 `/opt/signaling-deploy`，重跑安装脚本。
  证书没变 ⇒ pin 没变 ⇒ 客户端无动作。
- **证书回滚**：把上一版 `tls/` 三个文件放回部署包，重跑安装脚本，然后确认 pin 回到旧值
  （`install-signaling.sh` 会打印，`healthcheck.sh` 会核对）。
- **完全回滚**：`sudo bash install-signaling.sh --uninstall`。注意它会删掉
  `/var/lib/nycdesk/signaling`（TOFU 身份库）：客户端下次连接会重新学习设备身份。

## 8. 常见故障

| 现象 | 最可能的原因 | 怎么确认 | 处置 |
|---|---|---|---|
| `bind: address already in use` / 单元反复重启 | 8443 或 8444 被占 | `sudo ss -ltnp \| grep -E ':(8443\|8444)'` | 换端口或停掉占用者；**不要**改 SSH 端口腾位置 |
| 装完 `启动日志 pin … 与证书推导值不一致` | `server.pem` 与 `server.key` 不是一套；或 `ca.pem` 不是签发者 | `healthcheck.sh` 的「私钥与证书公钥匹配」 | 重签/换回配套的三个文件 |
| 客户端 `TLS_CHAIN_INCOMPLETE` | `server.pem` 只有叶子 | `grep -c 'BEGIN CERTIFICATE' server.pem` 应 ≥2 | 用 `fullchain` / 叶子+CA |
| 客户端 `TLS_PIN_MISMATCH` | 客户端 pins 还是旧值 | 服务端日志 `tls_pin=` vs 客户端 endpoint.json | 下发新 endpoint.json（不要关校验） |
| `healthz` 无响应但 TLS 正常 | 8444 被占或 hook 未监听 | `journalctl -u nycdesk-signaling \| grep hook` | 改端口（安装脚本第二个参数）后重装 |
| 服务起来就退出，日志有 `read-only file system` | identity store 路径不可写 | `ls -ld /var/lib/nycdesk/signaling` | 重新跑安装脚本重建目录（`StateDirectory` + `ReadWritePaths`） |
| 公网连不上、本机 `signtool ping` 正常 | 云安全组没放行 | 控制台看 SG 入站规则 | 只放行 `TCP 8443`，**不要**为了省事放开全部 |
| `systemctl status` 显示 `code=exited, status=2` | 参数错误（证书路径/端口） | `journalctl -u nycdesk-signaling -n 50` | 按日志改参数后重跑安装脚本 |
| Win10 主控端「连不上信令服务器」，服务端日志 `TLS_VERSION_REJECTED ... [303 302 301]` | 单元仍是 `-tls-min 1.3`（Win10 Schannel 最高只支持 1.2） | `systemctl show -p ExecStart --value nycdesk-signaling \| grep -o -- '-tls-min [0-9.]*'` | 用当前模板重装（`-tls-min 1.2`）并重启；Win11 客户端仍会协商 1.3 |

排查顺序固定为：**单元状态 → journald → healthz → signtool ping → 端口 → 安全组**。
先看服务端自证，再去客户端那边猜。

## 9. 日志与留证

- 服务日志：`journalctl -u nycdesk-signaling`（`-f` 跟踪，`-n 200` 回看，`--since` 按时间）。
- 安装/自检输出：安装脚本打到 stdout；交付时把 ⑥⑧⑩ 三条命令的**原样输出**贴进报告。
- 健康检查：`/opt/nycdesk/signaling/bin/healthcheck.sh`，退出码 `0` 正常 / `1` 运行期问题 /
  `3` TLS 策略拒绝（重试无用，先核对证书与 pin）。

## 10. 交付报告要写什么

- 服务器地址与端口；实例规格与系统版本。
- `签发 CA pin`（客户端 `endpoint.json` 的 `pins[0]`）与 `叶子 pin`。
- 证书有效期（`openssl x509 -in server.pem -noout -dates`）。
- `systemctl is-enabled/is-active` 的两行输出。
- ⑧ 健康检查的完整输出；⑬ 客户端冒烟的 PASS/FAIL 计数。
- 没做到的部分（例如安全组需要用户在控制台点、客户端还没接入）如实列出。

## 11. 临时放行开关（单来源失败限流）

只剩一个开关用于联调/现场排障。**默认值就是生产值**，改动要留痕（谁开的、为什么、什么时候关）。

| 开关 | 默认 | 放行值 | 打开后的后果 |
|---|---|---|---|
| `-lookup-fail-limit` | `10` 次 / 窗口（窗口由 `-fail-window` 控制，默认 1 分钟） | `0` = 关闭单来源失败限流 | 同一个来源可以无限次试码。6 位空间只有 10⁶ 个值，脚本单线程几分钟就能扫完。 |

（配对码有效期那个开关已随随机码一起删除：码由用户自设、没有到期时间，留一个只能设成"永不"的
TTL 旋钮等于给运维一个骗人的开关。）

### 打开

用安装脚本的参数传入（脚本把它填进单元的 `ExecStart=`，模板里对应 `@RELAXED_ARGS@`）。
**不要手改单元文件**：下次安装会按模板重写，手改会被静默覆盖 —— 而"放行被关掉"这件事没人会发现。

```bash
cd /opt/signaling-deploy
sudo bash install-signaling.sh 100.27.204.28 8443   --cert tls/server.pem --key tls/server.key --ca tls/ca.pem   --lookup-fail-limit 0
sudo systemctl restart nycdesk-signaling
```

装完先确认**日志真的承认了**这个值 —— 这是唯一可信的证据（flag 拼错时服务器会照常启动）：

```bash
journalctl -u nycdesk-signaling --since '1 min ago' | grep -E 'code_source|fail_limit'
# 常态：  pair_code_source=preset (server does not generate codes) lookup_fail_limit=10
# 放行中：… lookup_fail_limit=0 (disabled, INSECURE)
```

巡逻可以直接 `grep -i INSECURE`：命中的机器都处在放行状态。

### 改回

同一条命令去掉 `--lookup-fail-limit` 再跑一次，然后确认日志回到 `lookup_fail_limit=10`。

### 注意事项

- 只关**单来源**失败限流。单码节流（同一码值 5 次失败后锁定 10 分钟）仍然生效，
  它由 `-max-attempts-per-code` / `-code-lock` 控制；联调要连续试同一个码，得一起放开。
- 关掉以后不要再对外网开放这台服务器 —— 它等于把"猜码"这件事的成本降到零。

## 12. 配对码只由用户设定（没有开关可切）

**行为是固定的**：服务端不生成、也不下发配对码。`register` 请求必须带 `pair_code`
（被控端自设的 6 位数字），没带就回 `PAIR_CODE_REQUIRED`，**且不建立任何注册**（不留半条记录、
不占码表、不写 TOFU 库）。`register_reply` 里也没有 `pair_code` 字段。

为什么不再提供开关：用户要求码 100% 由他自己定。留一个"服务端也能发码"的开关，
就总有一条路径能让屏幕上的码与用户设的码不是同一个 —— 那种故障在客户端表现为
"码明明填对了却连不上"，而服务端日志一切正常。要恢复老行为等于回退 schema_rev 19。

### 升级顺序（写死）

**先升级被控端并设好码，再升级服务端。**

- 新被控端 → 旧服务端：兼容（`pair_code` 字段 rev 17 就有），随时可以升。
- 旧被控端 → 新服务端：旧被控端注册会收到 `PAIR_CODE_REQUIRED`，宿主打一句中文提示后退出码 2。
  这是**有意**的明确失败；若先升服务端，就等于在升级窗口里让老被控端全部注册不上。

### 部署后自查

```bash
journalctl -u nycdesk-signaling --since '5 min ago' | grep code_source
# 必须是：pair_code_source=preset (server does not generate codes)
```

被控端侧的对应证据（宿主启动日志）：

```
pair_code=<redacted> pair_code_len=6 device_id=… candidate=… signaling=… tls=1.3（Win10 主控端为 tls=1.2-legacy；码值不进日志，NYCD-351 N-01）
pair_code_source=preset expires=never
```

### 常见故障

| 现象 | 原因 | 处置 |
|---|---|---|
| 宿主退出码 2、`pair_code_required reason=missing-preset` | 被控端没设码（或设置文件被清掉/损坏） | `--pair-code <6 位数字>` 设一个 |
| 注册收到 `PAIR_CODE_REQUIRED` | 该被控端版本还在走无码注册 | 升级被控端并设码 |
| 主控端输码 `PAIR_CODE_INVALID` | 输的不是被控端设的那个码 | 看宿主日志 `pair_code=<redacted>` / `pair_code_source=` / `pair_code_persist=` 行与设置文件 |
| 宿主 `PAIR_CODE_TAKEN` | 这个码被另一台**在线**被控端占着 | 换码，或把占用的那台停掉 |

## 13. 装完之后：把哪个串发给客户端、客户端怎么用

自建服务器最费口舌的一步一直是「告诉别人怎么连」。现在安装脚本最后会直接打印出来，
不用再从证书、单元、防火墙规则里拼地址。

### 13.1 脚本给什么

安装结束（以及 `--dry-run`）都会打印这么一段：

```
== 发这个给客户端 ==
  服务器串:  signal.example.com:8443     （host 取自本次安装的主机名，port 取自单元的 -listen）
             客户端粘这一条就够；二维码内容是同一个串。
  连接串:    <配对码>@signal.example.com:8443
             例：A1B2C3D4@signal.example.com:8443 —— 把 A1B2C3D4 换成被控端上设的那个码。

  二维码（内容 = signal.example.com:8443）：
    ▀▄▀▀▄ …（终端里是半块字符；控制台编码放不下半块时自动退成两倍宽的 ASCII 方块）
```

三者的关系只有一句：**连接串 = 配对码 + `@` + 服务器串**，二维码画的只是服务器串。

- **为什么不把码画进二维码**：配对码由被控端自己设、随时会改（`docs` §12），而二维码会被印进
  交付文档、贴在墙上、截进聊天记录。带码的图一改码就作废，`host:port` 在整个部署生命周期里不变。
- **为什么服务器串是 `host:port` 而不是只给 host**：客户端要填的就是这两段；端口是安装脚本
  第二个参数，靠记忆复述最容易错一位，而错了的表现是「连不上」，与证书、pin、防火墙问题
  长得一模一样。

### 13.2 把哪个发给谁

| 你手上是什么 | 发给谁 | 对方怎么用 |
|---|---|---|
| **服务器串** `host:port` | 第一次用这套服务器的客户端 | 填「信令服务器地址」+「信令端口」两项（今天是两个框，见下），之后记住 |
| **二维码**（内容 = 服务器串） | 同上，适合面对面或截图 | 扫码得到服务器地址 |
| **连接串** `<配对码>@host:port` | 每次要连的客户端 | 一个输入框粘贴：`@` 前是配对码（被控端设的），后面是服务器 |

**今天的客户端（main 分支）**是两个/四个独立输入框，扫码与「一框粘贴连接串」属于
P0 落地前请按下面这样发：

- **Android**：设置页依次填「信令服务器地址」「信令端口」「配对码」（`apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt:974-977`）；
  「TLS pin」一栏今天仍是必填，值就是脚本打印的**签发 CA pin**（见 13.3）。
- **Windows 冒烟/命令行**：`nycdesk_client.exe --via-signaling <host:port> --code <码> --tls-pin <pin>`
  （`native/client/main.cpp:1007-1010` 在 `--tls-pin` 为空时直接退出 2）。

P0 落地后这两处都会收敛成一个输入框：粘连接串或扫码，只输码（或只粘串）。本文 13.3 讲的是那时的口径。

### 13.3 自建不需要 pin（TOFU）：它今天意味着什么

**结论**：会话的认证边界是 **SRP-6a + 配对码**，不是证书 pin（原 trust-bootstrap 计划 §1：
`native/common/src/session/host_runner.cpp:146` 的 `auth_srp = !require_code.empty()`）。所以：

- **服务器身份（TLS）走 TOFU**：客户端第一次连上记下服务器的身份指纹，之后变了只提示、不阻断。
  自建场景**不需要给任何客户端分发 pin，也不需要公信 CA** —— 自签证书完全够用，因为客户端信任的是
  「第一次见到的那台服务器」，不是系统根证书。中间人拿不到配对码，做不到冒充（同一份方案 §5）。
- **当前实现的差额**（照实写，别当已验证）：仓库 main 上的客户端**还没落地 TOFU**——
  `endpointconfig` 允许 `pins` 为空（`server/signaling/internal/endpointconfig/config.go:149` 与 `:184`），
  但客户端仍要求 pin。P0 合入前，自建部署的一次性动作是：把脚本打印的**签发 CA pin** 填进客户端
  （Android 的「TLS pin」框）或 `--tls-pin`。P0 合入后这一项变成「高级（可选）」。
- **服务端侧今天就没有要分发的东西**：脚本只是把 pin 打出来给你参考/核对，
  服务端自己不出示任何「需要客户端预装」的文件。

> 想提前按 TOFU 口径验收的人：现在给它填一个错的 pin，会得到 `TLS_PIN_MISMATCH`（故意的显式失败，
> 不会静默降级）。P0 合入后同样的错 pin 才会变成「提示可继续」。

### 13.4 随时重新打印：`--print-connect`

运维不必翻安装日志，也不必记得当时填了什么：

```bash
sudo bash /opt/signaling-deploy/install-signaling.sh --print-connect
```

它**只读不改**，取值来源固定为实际配置，不接受手写地址：

| 字段 | 取自 |
|---|---|
| 端口 | systemd 单元 `ExecStart=` 里的 `-listen <addr>:<port>`（`/etc/systemd/system/nycdesk-signaling.service`） |
| 主机名 | 证书 `server.pem` 里的第一张 DNS SAN（没有就用第一个非回环 IP SAN） |
| SAN 列表 | 原样打印出来，便于核对客户端该用哪个名字 |

输出样例：

```
== 当前部署（读自实际配置）==
  单元:      /etc/systemd/system/nycdesk-signaling.service
  监听:      0.0.0.0:8443   -> 端口 8443
  证书:      /opt/nycdesk/signaling/tls/server.pem
  SAN:       DNS:signal.example.com, IP Address:203.0.113.10, DNS:localhost

== 发这个给客户端 ==
  服务器串:  signal.example.com:8443     （主机名取自证书 SAN，端口取自单元的 -listen）
  …
```

几个刻意的拒绝：

- 单元里没有 `-listen` → **退出 1**，不猜默认端口（猜出来的串与真实监听不一致，比不给更糟）。
- 带位置参数（例如 `--print-connect 1.2.3.4 8443`）→ **退出 2**：要打印就必须以配置为准。
- 读 `server.pem` 需要 root（它是 `0600 root:nycdesk`），所以用 `sudo`；确实拿不到时
  用 `--cert <可读的叶子证书>` 指定一份，或 `--unit <路径>` 指向别的单元。

### 13.5 三件容易踩的事

| 现象 | 原因 | 处置 |
|---|---|---|
| 装完多一行 `WARN: 证书 SAN 里没有 '<域名>'` | 客户端会用这个域名连，但证书没签它 | 要么让客户端连证书里的名字，要么用 `--hosts` 含该域名重签证书（重签 = 换 pin，见 §6） |
| `--print-connect` 说「前置代理形态：端口只监听回环」 | 单元是 `-listen 127.0.0.1:<port>`（muxd/nginx 转发形态） | 客户端要连代理的**对外地址**；脚本不猜代理地址，只把这件事指出来 |
| 装完只有串、没有二维码 | 服务器上没有可用的 `python3` | 连接串照用（手输即可）；`apt install python3` 后重跑 `--print-connect` 就有码 |

二维码渲染器是部署包自带的 `connect-qr.py`（纯标准库，不需要目标机装任何包）；
`predeploy-check.sh` 会先跑一次它的自检，编码器坏在打包机上就会被拦住。
