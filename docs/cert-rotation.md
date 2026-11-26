# 生产证书轮换与应急 runbook

本文是 `tools/pki/` 四个脚本的配套操作手册。每个动作都写明**谁执行、在哪台机器、怎么验证成功**——
证书操作最容易出的错不是命令写错，而是「在错误的机器上执行了正确的命令」。

```
离线根 CA（10 年，私钥离线，只签中间 CA）
  └── 中间 CA（2 年，私钥在签发机，签叶子）      ← 客户端钉的就是这一层（D-053）
        └── 叶子证书（90 天，每次换新私钥；SAN = 域名 + 弹性IP + 127.0.0.1 + localhost）
```

客户端钉**中间 CA**，不钉叶子：叶子每 90 天换新私钥时客户端配置**零动作**，叶子私钥泄露时
pin 校验仍然有效。代价是服务端必须发链（`cert.pem` = 叶子 + 中间）。为什么这么选，
两个场景的完整推演见 `docs/endpoint-config.md` §1.1。

## 0. 角色与机器

| 代号 | 机器 | 存放什么 | 谁能登 |
|---|---|---|---|
| **根机** | 离网，拔网线 | `<pki>/root/ca.key`（签发权）、`root/ca.crt` | 运维 A（双人陪同） |
| **签发机** | 运维自己的联网机器 | `<pki>/intermediate/<id>/ca.key`、`root/ca.crt`、`leaf/*` | 运维 A |
| **服务器** | AWS Ubuntu 22.04 | `/opt/nycdesk/signaling/tls/`（0600，root） | 运维 B（sudo） |
| **客户端** | 桌面 / Android | `endpoint.json` 里的 `pins` | 运维 B（随包下发） |

硬规则：

- **根私钥永不进入联网机器**。签发机上有 `root/ca.key` 就等于根 CA 在线，整条设计的价值归零。
- **叶子私钥只在签发机生成**（`issue-leaf.sh` 负责），不 scp 到服务器上现生成，也不在任何实例里跑 openssl。
- 任何一步的私钥都不进 git、不进 chat、不进工单附件。

先确认工具链：

```bash
openssl version          # 需要 3.x；脚本用 -ext/-addext 与新式 pkey 输出
bash tools/pki/inspect.sh --help
```

---

## 1. 初次建立（一次性）

**执行人：运维 A，在根机（离网）**

```bash
bash tools/pki/init-root.sh --pki /media/usb/nycdesk-pki          # 交互输入 OFFLINE-CA
bash tools/pki/init-intermediate.sh --pki /media/usb/nycdesk-pki  # 默认 --name I1
```

**验证成功**：两条命令都以 `EXIT=0` 结束，且打印出两个不同的 SPKI pin；`root/ca.key` 的权限是 `600`。

**然后**：把 `<pki>/intermediate/I1/` 与 `<pki>/root/ca.crt` 拷到签发机（保持目录布局），
根机上的 `root/ca.key` 写入两处物理隔离的介质后删除。根机从此关机入库。

**验证根私钥确实不在签发机上**：

```bash
ls <pki>/root/          # 只应有 ca.crt 与 openssl.cnf，不应有 ca.key
```

---

## 2. 常规续期（每 90 天）

**执行人：运维 A，在签发机**

### 2.1 签新证书

```bash
bash tools/pki/issue-leaf.sh signal.aisvr.asia 203.0.113.10 --pki <pki>
```

脚本会：生成**新的**叶子私钥 → 由中间 CA 签 → 断言 SAN 四个条目齐全 → 输出目录与两个 pin。
输出目录形如 `<pki>/leaf/signal.aisvr.asia-1013/`。

**验证成功**（在签发机上，部署前）：

```bash
bash tools/pki/inspect.sh <pki>/leaf/signal.aisvr.asia-1013/server.pem \
  --pki <pki> \
  --expect-dns signal.aisvr.asia --expect-ip 203.0.113.10 \
  --min-days 80
```

必须看到 `== 结论 == OK`，且 `leaf_spki_pin` 与 `issue-leaf.sh` 最后打印的一致。
如果 `上次 pin` 与本次相同，脚本会直接失败——那是私钥被复用的信号，别绕过。

### 2.2 装到服务器

**执行人：运维 B，在服务器（sudo）**

```bash
scp <签发机>:<pki>/leaf/signal.aisvr.asia-1013/{server.pem,server.key,ca.pem} root@<主机>:/root/
sudo bash install-signaling.sh signal.aisvr.asia 3000 203.0.113.10 --production \
     --cert /root/server.pem --key /root/server.key --ca /root/ca.pem
```

**验证成功**：脚本自身在结尾做三件事并通过——`healthz` 有响应、启动日志里的 `tls_pin=` 与
从证书推导的 **中间 CA** pin 一致、`signtool ping`（TLS 1.3 + CA + 中间 CA pin）通过。
三者缺一即 `FAIL` 退出。脚本还会自己验一遍"`--ca` 里的证书确实签发了这张叶子"，
对不上就直接拒绝安装（证书文件给错时 pin 会算出一串看起来正常的 hex，自检会变假绿）。

外部复核（任意机器，证书已上线后）：取链上**第 2 张**（中间 CA）的 SPKI 指纹，
它必须等于 `issuer.pin`：

```bash
openssl s_client -connect signal.aisvr.asia:3000 -servername signal.aisvr.asia -showcerts </dev/null 2>/dev/null \
  | awk '/BEGIN CERTIFICATE/{n++} n==2{print} /END CERTIFICATE/ && n==2{exit}' \
  | openssl x509 -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256
```

顺带确认服务端**确实在发链**：`-showcerts` 的输出里至少有两段 `BEGIN CERTIFICATE`。
只有一段就说明 `cert.pem` 少配了中间证书，新客户端会报 `TLS_CHAIN_INCOMPLETE`。
（`openssl x509 -noout -pubkey` 只看第一张，所以上面的管道必须先按段切出第 2 张。）

### 2.3 客户端

**常规续期（换叶子，中间 CA 不变）：客户端零动作。** 钉的是中间 CA，`endpoint.json` 里的
`pins` 一个字都不用改——这条已实测：同一份 `endpoint.json`，先把 `server.pem` 换成新叶子，
客户端仍然连得上（日志里的 `tls_verified pin=` 前后一致）。

只有下面两种情况才需要下发新 `pins`：

- **中间 CA 轮换**（§3）：`pins` 里加新中间 CA 的 pin（先加后减，最多 4 条）；
- **换了一整套 PKI**（新根、新中间）：视为新部署，`pins` 整体替换。

**旧客户端（钉叶子的版本）** 仍然能用：叶子还在链首，它比的正是那张。但它们**不享受**零动作
——每次续期都要给它们推新 pin。所以升级客户端本身就是一次"把续期成本降到零"的动作。

### 2.4 收尾

- 确认新证书生效后，删除签发机上上一版叶子的 `server.key`（`<pki>/leaf/<旧目录>/server.key`）。
  留着旧私钥没有任何运维价值，只扩大泄露面。
- 服务器上的 `/root/server.key` 也要删（`install-signaling.sh` 已经把 0600 的副本装进 `/opt/nycdesk/signaling/tls/`）。

---

## 3. 中间 CA 轮换（每 2 年，或中间 CA 疑似泄露）

要点：**先加后减**——新 pin 与旧 pin 同时出现在 `endpoint.json` 的 `pins` 里（上限 4 条，
见 `docs/endpoint-config.md` §3），两个端点同时在线，切换完成后才撤旧的。

| 步 | 执行人 / 机器 | 动作 | 验证 |
|---|---|---|---|
| 1 | 运维 A / 根机 | `bash tools/pki/init-intermediate.sh --pki <pki> --name I2` | 打印出 I2 的 SPKI pin，与 I1 不同 |
| 2 | 运维 A / 签发机 | 把 `intermediate/I2/` 拷过去 | `ls <pki>/intermediate/` 同时有 `I1`、`I2` |
| 3 | 运维 A / 签发机 | `issue-leaf.sh … --name I2`（**必须显式给 --name**，否则多张并存时脚本拒绝运行） | `inspect.sh` 的 `issuer_spki_pin` 等于 I2 的 pin |
| 4 | 运维 B / 服务器 | 按 §2.2 部署新证书 | `signtool ping` 通过 |
| 5 | 运维 B / 客户端 | `endpoint.json` 的 `pins` 写 `[I2_pin, I1_pin]`（新在前） | 新客户端能连；**旧客户端也能连**（双 pin 的意义就在这一刻） |
| 6 | — | 观察一个发布周期 | 无握手失败 |
| 7 | 运维 B / 客户端 | `pins` 只留 `[I2_pin]` | 新客户端能连 |
| 8 | 运维 A / 签发机 | 删 `<pki>/intermediate/I1/ca.key`；根机 `openssl ca -revoke` 吊销 I1 | `inspect.sh` 仍能用 I2 签新叶子 |

第 5 步是整条流程里唯一有「两端点同时有效」的窗口，别跳过它直接换 pin——那是零宽度的切换，
任何还没更新的客户端都会在那一刻断掉。

---

## 4. 泄露应急

### 4.1 叶子私钥泄露（最常见：服务器被拿下、私钥进了镜像或备份）

影响面：攻击者能对**钉了这张叶子**的客户端冒充服务端。他不能签新证书，但现有 pin 对他无效。

1. **立刻换私钥重签**（签发机）：`issue-leaf.sh` —— 90 天内本就要换，这里是提前换。
2. **服务器重装或至少重建实例**后按 §2.2 部署。私钥泄露通常意味着机器已被控制，
   只换证书不重装等于把新私钥再交出去一次。
3. **客户端不需要动**：钉的是中间 CA，换叶子不改变 `pins`。早期还在钉叶子的旧客户端
   （升级前的版本）必须推新 pin，否则它们会 `TLS_PIN_MISMATCH`——这也是尽快把客户端
   升级到钉中间 CA 的理由之一。
4. 账本：`<pki>/intermediate/I1/index.txt` 里记录该叶子 serial → 吊销：

```bash
# 签发机
openssl ca -config <pki>/intermediate/I1/openssl.cnf -revoke <pki>/leaf/<dir>/server.pem
openssl ca -config <pki>/intermediate/I1/openssl.cnf -gencrl -out <pki>/intermediate/I1/crl.pem
```

**关于吊销的实话**：客户端用的是 SPKI pin，**不查 CRL/OCSP**（`secure.ClientConfig` 只做链校验 + pin）。
所以吊销的实际作用是审计与「中间 CA 被吊销后不许再签」的记账，真正的止损动作是
**换私钥 + 换 pin**。别把 CRL 当成断路开关来汇报。

### 4.2 中间 CA 私钥泄露（签发机被拿下）

影响面：攻击者能签任意叶子，包括给 `signal.aisvr.asia` 签——他可以直接冒充服务端，
**且钉叶子/钉中间都拦不住**（他签出来的叶子链就是真的）。这是最严重的单点。

1. 立即把 `<pki>/intermediate/<id>/ca.key` 从所有联网机器移走。
2. 根机（离网）上 `openssl ca -revoke <pki>/intermediate/<id>/ca.crt`，再 `-gencrl`。
3. 按 §3 用 `--name I2` 建新中间 CA。**旧的中间 pin 必须从客户端 `pins` 里立刻删掉**（不等重叠期）。
4. 重新签发所有叶子；所有客户端下发只含新 pin 的 `endpoint.json`。
5. 复盘签发机的入侵路径——中间 CA 私钥放在联网机器上就是这个架构里最薄的一环，
   §6 列了把它挪到 HSM/离线签名的方向。

### 4.3 根私钥泄露

信任的根没了。客户端钉的是中间 CA，所以**攻击者不能直接用根冒充**（他没有客户端信任的中间 CA 私钥）。
但如果他能用根签出新中间 CA 并让客户端信任——只有当客户端 pin 也在那次攻击中被替换时才行。

现实处置：视为「PKI 全部重建」。新根 → 新中间 → 新叶子 → 全客户端换 pin（或换包内置的信任锚）。
没有可以在线完成的补救动作，这是设计上的可接受代价：根私钥离线，它的泄露概率应与「保险柜被打开」同级。

---

## 5. 回滚

| 场景 | 回滚动作 |
|---|---|
| 新叶子部署后服务起不来 | 用上一版 `server.pem/server.key/ca.pem` 重跑 `install-signaling.sh --production`（脚本只覆盖 tls 目录，不动数据） |
| 新 pin 下发后部分客户端连不上 | `endpoint.json` 的 `pins` 写回旧 pin（或同时写新旧两条），先恢复连接再查 |
| 新中间 CA 有问题 | 客户端 `pins` 退回只含旧中间 pin；新签的叶子作废重签 |

回滚的边界：**证书有效期不可回滚**。旧证书一旦过期，回滚到它等于没有服务；
所以 §2.1 的 `--min-days 80` 与 inspect 的 14 天告警是硬门槛，不是建议。

### 5.1 握手失败先看这三个信号（别猜网络）

`signtool ping` / 客户端日志里的分类码直接指向处置动作，**按码办事，不要先怀疑网络**：

| 看到什么 | 含义 | 处置 |
|---|---|---|
| `TLS_PIN_MISMATCH` | 链是完整的，但签发 CA 与客户端 `pins` 不符 | 换客户端 `pins`（或中间 CA 轮换期的双 pin） |
| `TLS_CHAIN_INCOMPLETE`（exit=3） | 客户端信任池里**有**那张中间 CA，但服务端只发了叶子 | 服务端 `cert.pem` 补成"叶子 + 中间" |
| `TLS_HANDSHAKE_FAILED: x509: certificate signed by unknown authority`（exit=1） | **若看到这句，先看服务端有没有发中间证书**。信任池里只有根（生产形态）时，Go 的标准链校验会先断，`TLS_CHAIN_INCOMPLETE` 就永远打不出来 | 同上；确认 `openssl s_client -showcerts` 有两段证书 |

最后一行是最容易被误判的：它长得像"客户端不信任这台服务器"（CA 配错了），实际常见原因却是
**服务端少发了一张中间证书**。两个独立来源——客户端日志 + `openssl s_client` 实际出示的证书——
对上了才算通过，只看客户端日志会得到"看起来完美通过"的假绿。

---

## 6. 与部署脚本 / 客户端的对接现状（必读，别假设）

### 6.1 已经对上的部分

| 交付物 | 消费方 | 状态 |
|---|---|---|
| `server.pem`（叶子+中间） | `install-signaling.sh --cert` | 对得上；脚本**要求**带链，只有叶子直接 `FAIL` |
| `server.key`（0600） | `install-signaling.sh --key` | 对得上（脚本要求 `BEGIN PRIVATE KEY`） |
| `ca.pem`（中间+根） | `install-signaling.sh --ca` | 对得上；脚本用它推导 pin，并验证"它确实签发了这张叶子" |
| `issuer.pin`（中间 CA 的 SPKI） | 部署脚本的 `server.pin`、`signtool ping -tls-pin`、客户端 `pins` | **同一口径**：三处都是链上签发 CA 的 SPKI SHA-256 |
| `server.pin`（叶子 SPKI） | 切换期核对旧客户端、审计 | 部署脚本另存为 `server-leaf.pin`，不再作为客户端要钉的值 |

### 6.2 客户端钉中间 CA（已落地，D-053）

三处校验点钉的对象都是**签发叶子的那张 CA**，且都只看对端**实际出示**的链
（不去本地根库补全——那会让"服务端没配链"在恰好装了中间 CA 的机器上通过、在别的机器上失败）：

- Go：`server/signaling/internal/secure/client.go` 的 `VerifyConnection` → `IssuingCA` +
  `PinSet.Verify`；链不足两张返回 `ErrChainIncomplete`；
- Android：`TlsPin.chainAndPinTrustManager` 走 `issuerOf`，链不足抛 `TLS_CHAIN_INCOMPLETE`；
- Windows：`native/win_media/tls_schannel.cpp` 取 Schannel 手上的对端证书
  （0x5F `REMOTE_CERTIFICATES` 优先；实测在手动校验凭据下不可用，退回 0x75
  `SERIALIZED_REMOTE_CERT_CONTEXT`），按"谁的签名能验出叶子"挑签发者；
  `PeerPinSubject::kIssuerCA` 时才走这条路，挑不出来就是 `Status::ChainIncomplete`。

会话通道（P2P 媒体/键鼠）不在其中：被控端身份是自签叶子，那里钉叶子
（`session_pins` / `--peer-tls-pin`），没有中间 CA。

`issue-leaf.sh` 仍然同时打印两个 pin：`issuer_spki_pin` 是客户端要填的，`leaf_spki_pin`
只在核对旧客户端与审计时有用。**别把 leaf pin 写进 `endpoint.json`**——新客户端会拿中间 CA
的 SPKI 去比它，结果只有一种：`TLS_PIN_MISMATCH`。
