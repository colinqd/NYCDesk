# tools/pki —— NYCDesk 生产证书签发工具

四个 bash 脚本（依赖 `openssl` 3.x 与 GNU `date`），操作手册见 [docs/cert-rotation.md](../../docs/cert-rotation.md)。

| 脚本 | 在哪跑 | 作用 |
|---|---|---|
| `init-root.sh` | **离网根机** | 建 10 年根 CA，只签中间 CA |
| `init-intermediate.sh` | 离网根机 | 根签 2 年中间 CA（`pathlen:0`），签完把中间 CA 拷到签发机 |
| `issue-leaf.sh <域名> [弹性IP]` | 签发机 | 中间 CA 签 90 天叶子，**每次换新私钥**，输出 cert/key/pin |
| `inspect.sh <证书>` | 任意 | 打印 SPKI pin / SAN / 有效期 / 签发链，并做断言（运维唯一核对入口） |

```bash
# 离线根机
bash tools/pki/init-root.sh --pki /media/usb/nycdesk-pki
bash tools/pki/init-intermediate.sh --pki /media/usb/nycdesk-pki

# 签发机（只带 intermediate/ 与 root/ca.crt）
bash tools/pki/issue-leaf.sh signal.aisvr.asia 203.0.113.10 --pki /srv/nycdesk-pki
bash tools/pki/inspect.sh /srv/nycdesk-pki/leaf/signal.aisvr.asia-1001/server.pem \
  --pki /srv/nycdesk-pki --expect-dns signal.aisvr.asia --expect-ip 203.0.113.10 --min-days 80
```

设计要点（改脚本前先读这段）：

- **SAN 由参数推导**，规则与 `tools/deploy/aws-ubuntu22/install-signaling.sh` 逐字一致
  （`DNS:<域名>,IP:<弹性IP>,IP:127.0.0.1,DNS:localhost`）。手写 SAN 少一个名字的后果是
  「本机能连、公网不能连」或「域名能连、IP 直连不能连」，都要到故障当天才发现。
- **pin 是对 SPKI DER 做 SHA-256**，与 `install-signaling.sh` 的 `pin_of_cert` 逐字节等价，
  所以两边打印的 pin 不一致就是真不一致。
- **PKI 目录不允许落在 git 工作区内**（脚本会拒绝并退出）：一次 `git add -A` 就把 CA 私钥写进历史，
  而 git 历史里的密钥等于永久泄露。
- `issue-leaf.sh` 在落盘前做自检：`CA:FALSE`、私钥配对、链验到根、SAN 四项齐全、
  pin 形状正确、且**与上次同域名的 pin 不同**（私钥复用守卫）。
- 输出里的 `server.pin` 是叶子 pin（现役客户端校验的值）；`issuer.pin` 是中间 CA 的 pin
  （客户端 `endpoint.json` 的 `pins` 填这个）。两者的区别见 runbook §6 与
  `docs/endpoint-config.md` §1.1。
