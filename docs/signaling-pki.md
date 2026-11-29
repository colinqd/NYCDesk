# 信令服务器的证书体系：自签 pin、Let's Encrypt、step-ca

这篇回答一个问题：**信令服务的 TLS 身份从哪来、换的时候客户端要不要动。**
部署步骤见 `docs/signaling-deploy-runbook.md`；pin 的字段与校验语义见
`docs/endpoint-config.md` §1.1 与 `docs/pin-manifest.md`。

## 1. 一条不能变的口径：客户端钉的是**签发 CA**

```
自签根 / 中间 CA（私钥不在服务器上）      ← 客户端 pins 钉的是这一层的 SPKI
  └── 叶子证书 server.pem（服务器上）      ← 90 天/825 天到期就换，pin 不变
```

- pin = 对证书 **SubjectPublicKeyInfo DER** 做 SHA-256，不是对整张证书。
- `server.pem` 必须是**叶子 + 签发 CA**（叶子在前）：客户端要从链里找到签发者，
  找不到就报 `TLS_CHAIN_INCOMPLETE`（不是"降级为校验叶子"）。
- 钉 CA 而不是叶子：换叶子对客户端零动作；叶子私钥泄露时 pin 仍然有效。

核对 pin（服务端、安装脚本、`signtool` 用的是同一个算法）：

```bash
openssl x509 -in ca.pem -noout -pubkey \
  | openssl pkey -pubin -outform DER \
  | openssl dgst -sha256 -hex
```

## 2. 当前方案：devcert 自签（无域名也能上线）

```bash
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh \
     --hosts signal.example.com,203.0.113.10,127.0.0.1,localhost --port 8443
```

产物在 `dist/signaling-deploy/tls/`：自签 CA（10 年）、ECDSA P-256 叶子（825 天）、
`server.pin`（**CA 的** pin）、`server-leaf.pin`（叶子的 pin，审计用）。同时生成
`endpoint.json` 与签名 manifest。

适用与代价：

| 适用 | 代价 |
|---|---|
| 没有域名、没有企业 PKI，只有一台 IP 服务器 | pin 必须**带外分发**（随客户端配置/配对流程），首次信任靠人工核对 |
| 内网、受控客户端 | CA 私钥按 devcert 设计**不落盘**：想"只换叶子、pin 不变"做不到，换 SAN 等于换整套身份 |

`devcert` 不保存 CA 私钥是有意的（它是开发工具）。**正因为如此**：`--hosts` 一变就要重新
签发一整套证书、pin 跟着变、所有客户端得更新 `endpoint.json`。`gen-server-cert.sh` 因此
默认拒绝覆盖已有证书，覆盖必须 `--force`。

> 如果后续需要「CA 长期不变、只换叶子」，用 `tools/pki/issue-leaf.sh`（离线根 + 中间 CA），
> 或用下一节的 step-ca。两者的 pin 口径与本方案完全一致。

## 3. 换成 Let's Encrypt

**先说清楚代价，再给命令**：LE 的签发中间证书会轮换（不同链、不同代际），而 pin 钉的正是
签发者。LE 证书 90 天到期、每次都换叶子私钥 —— 叶子换不影响 pin，但**中间证书换代时 pin 会变**。
所以 LE + pin 的组合要求你：

1. 用**多 pin**：`endpoint.json` 的 `pins` 可以放多条（上限见 `docs/endpoint-config.md` §2.2），
   把当前与下一代的 LE 中间证书 SPKI 都放进去；客户端命中任意一条即可。
2. 或者接受每次 LE 换中间证书时推一次配置 —— 那就等于回到"钉叶子"的运维成本。

签发（DNS-01，不占 80 端口，也就不会和任何已有服务抢端口）：

```bash
sudo apt-get install -y certbot          # 这一步会装 certbot，属于运维显式决定
sudo certbot certonly --dns-<provider> -d signal.example.com
# 输出：/etc/letsencrypt/live/signal.example.com/{fullchain.pem,privkey.pem,chain.pem}
```

安装（`--cert` 必须是 fullchain = 叶子 + 中间）：

```bash
sudo bash install-signaling.sh signal.example.com 8443 \
  --production \
  --cert /etc/letsencrypt/live/signal.example.com/fullchain.pem \
  --key  /etc/letsencrypt/live/signal.example.com/privkey.pem \
  --ca   /etc/letsencrypt/live/signal.example.com/chain.pem
```

注意三件事：

- **不要**把 `privkey.pem` 从 LE 目录里"拷一份到 /opt"就删掉源文件：certbot 续期写的是
  `/etc/letsencrypt/live/...`，安装脚本每次会从那里取最新副本并重启。手工副本一定会过期。
- 续期后必须重新跑一次安装脚本（它按内容比较：叶子变了才重启）。
  `certbot renew` 的 deploy hook 可以挂这条命令，但**不要**让 renewal 自动改 pin。
- 公网 CA 的场景下 `ca.pem` 是中间证书，`--tls-ca` 用它做链校验；客户端仍按 pin 判定身份。

## 4. 换成 step-ca（推荐给"要长期稳定 pin"的部署）

step-ca 让 CA 长期在线、签发短周期叶子，pin 一次定死：

```bash
# 签发机上（一次）
step ca init --name NYCDesk --dns signal.example.com --address :9000
step ca root root.crt

# 服务器上（换叶子，pin 不变）
step ca certificate signal.example.com server.crt server.key \
  --ca-url https://ca.internal:9000 --root ca.crt --not-after 2160h
cat server.crt ca.crt > chain.pem          # 叶子 + 中间，顺序不能反
```

```bash
sudo bash install-signaling.sh signal.example.com 8443 \
  --production --cert chain.pem --key server.key --ca ca.crt
```

`step-ca` 的中间 CA 长期不变 ⇒ `server.pin` 长期不变 ⇒ 续期只重启进程，客户端零动作。
短周期叶子（24h~90d）还能把叶子私钥泄露的窗口压到很小。

## 5. 换证书的三种情形（决定要不要动客户端）

| 情形 | pin | 客户端动作 |
|---|---|---|
| 同一 CA 下换叶子（续期） | 不变 | **零动作**；服务器换文件 + 重启 |
| 换签发 CA（新 PKI、新 step-ca、换 LE 中间证书） | 变 | 下发新的 `endpoint.json`（host/port/pins 一起换） |
| 换地址/端口 | 通常也变 | 同上；三者在同一个 endpoint 对象里，不能只改一半 |

换 CA 的完整步骤见 `docs/signaling-deploy-runbook.md` §6；`gen-server-cert.sh --force`
与 `install-signaling.sh` 都会在 pin 变化时打印新旧值。

## 6. manifest：让客户端不用手抄 pin

`pki/manifest.json` 是**签名后的端点配置**（`docs/pin-manifest.md`），`pki/manifest-pub.pem` 是它的
验签公钥，两者都随客户端发布（客户端把前者的内容打进 assets、把后者的 SPKI 内置进 `TrustKeys`）。
签名私钥不进仓库，见 `pki/README.md`。

与本文的关系只有三条：

1. manifest 里的 `pins` 就是第 1 节那个 **签发 CA 的 SPKI pin**；换 CA 才换它。
2. `session_pins` **故意留空**：会话通道对端（Windows 宿主）用进程内一次性自签证书，没有稳定 pin。
   要把它写进 manifest，得先给宿主配固定 PFX（运维部署的身份），那本身是一次 pin 变更。
3. 换 pin ⇒ 重签 manifest（`version` 递增）⇒ **重新发版客户端**。这是冷签名的固有代价，
   所以「换地址/换 CA」要当成一次发布动作，而不是运维随手一改。

## 7. 禁止清单

- **不要**在客户端保留"跳过校验"的开关（`--tls-insecure` 之类）：`signtool` 刻意没有这个参数，
  要连自签服务端就 `--tls-ca` + `--tls-pin`。
- **不要**钉叶子：每次续期都要给全网客户端推配置，某次赶发布就会有人把校验关掉。
- **不要**把 CA 私钥放到服务器上（devcert 本来就不落盘；`tools/pki` 的根私钥必须离线）。
- **不要**把 `server.key` 打进部署包以外的任何地方（不进 git、不进聊天、不进工单附件）。
- **不要**在服务器的 `ProtectSystem=strict` 之外再给进程写证书目录的权限：进程只需要读证书。
