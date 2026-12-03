# 信令服务器部署包（Ubuntu 22.04 / 24.04）

这是一个**离线可搬运**的部署包：目标机不需要 Go、不需要网络、不需要编译，
只需要 `systemd`（≥249）、`openssl`、`curl`（Ubuntu 22.04/24.04 默认都有）。
首次实际部署验证：Ubuntu 24.04.5（systemd 255，x86_64）。

完整操作手册（含升级/续证/回滚/排障/12 条交付命令）在
`docs/signaling-deploy-runbook.md`；证书体系（自签 → Let's Encrypt / step-ca）在
`docs/signaling-pki.md`。

## 1. 在打包机上

```bash
# 1) 交叉编译 + 组包（产物 dist/signaling-deploy/，已 gitignore）
bash tools/deploy/aws-ubuntu22/build-deploy.sh

# 2) 生成这个部署的证书身份（叶子 + 签发 CA）+ 客户端 endpoint.json + manifest
#    --hosts 必须覆盖客户端会用的**所有**地址（域名、公网 IP、以及 127.0.0.1 供本机自检）
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh \
     --hosts signal.example.com,203.0.113.10,127.0.0.1,localhost --port 8443

# 3) 上线前自检
bash dist/signaling-deploy/predeploy-check.sh --port 8443 --host signal.example.com
```

`gen-server-cert.sh` 默认**拒绝覆盖**已有证书：重签会换 pin，所有客户端都要更新
`endpoint.json`。确实要换就加 `--force`，并把新的 `endpoint.json` 一起下发。

## 2. 搬到服务器

```bash
# 建议先传到 /opt 下的临时目录，再就地安装（不要在 /tmp 里跑：noexec 的机器上会失败）
scp -i ~/llmkey.pem -r dist/signaling-deploy user@HOST:/tmp/signaling-deploy
ssh -i ~/llmkey.pem user@HOST
sudo mv /tmp/signaling-deploy /opt/signaling-deploy
cd /opt/signaling-deploy
bash predeploy-check.sh --port 8443 --host <信令地址>   # 在目标机上再跑一遍（端口占用只有这里准）
sudo bash install-signaling.sh <信令地址> 8443 --production \
     --cert tls/server.pem --key tls/server.key --ca tls/ca.pem
```

装完脚本自己会做三件硬性自检：`/healthz`、启动日志里的签发 CA pin 与证书推导值一致、
`signtool ping` 走一次真实 TLS 1.3 握手。任何一项失败都会非零退出并打印服务状态。

之后随时可以复查：

```bash
sudo /opt/nycdesk/signaling/bin/healthcheck.sh --port 8443
```

## 3. 升级（同架构、同证书）

```bash
scp -i ~/llmkey.pem -r dist/signaling-deploy/* user@HOST:/opt/signaling-deploy/
ssh -i ~/llmkey.pem user@HOST 'cd /opt/signaling-deploy && sudo bash install-signaling.sh <地址> 8443 --production --cert tls/server.pem --key tls/server.key --ca tls/ca.pem'
```

安装脚本按内容比较：二进制没变就不重启；变了才 `systemctl restart`。
**不要**为了"确保生效"每次都重启——会话是长连接，重启会断掉所有在线会话。

## 4. 卸载

```bash
sudo bash install-signaling.sh --uninstall            # 保留 nycdesk 用户（同机 relay 可能也在用）
sudo bash install-signaling.sh --uninstall --purge-user
```

卸载会删除 `/opt/nycdesk/signaling` 与 `/var/lib/nycdesk/signaling`（后者是 TOFU 身份库，
删掉之后客户端下次连接会重新学习设备身份）。云安全组里的端口规则**不会**被删除，
那里只能你在控制台手动收回。

## 5. 边界（脚本刻意不做的事）

- 不碰 SSH：不改端口、不改 `sshd_config`、不重启 `ssh`。把人锁在服务器外面是最贵的故障。
- 不 `ufw disable`、不改默认策略：只在 ufw 已启用时追加一条 `allow <port>/tcp`。
- 不安装 nycdesk 之外的任何软件包；不下载任何东西。
- 不部署 relay：阶梯明确，relay 有独立的单元 `server/relay/nycdesk-relay.service`。
- 不自动续证：证书轮换是显式动作（`docs/signaling-pki.md`），装个 timer 去自动换 pin 更危险。

## 6. 包内文件

```
bin/signaling-linux-{amd64,arm64}   服务端（静态 ELF，CGO_ENABLED=0）
bin/signtool-linux-{amd64,arm64}    自检/冒烟客户端
systemd/nycdesk-signaling.service.in  单元模板（唯一来源，安装时渲染）
install-signaling.sh                幂等安装 / --uninstall / --print-connect（重新打印连接串与二维码）
connect-qr.py                       终端二维码渲染（纯标准库；装完/--print-connect 用它）
healthcheck.sh                      本地健康检查（安装后复制进 /opt/nycdesk/signaling/bin/）
predeploy-check.sh                  上线前自检（包完整性/证书/pin/端口/单元加固项）
smoke-client.ps1                    阶段 A 的真客户端冒烟（Windows 侧，仅开发机用）
tls/                                证书目录布局（见 tls/README.md）
pki/                                manifest 与验签公钥（见 pki/README.md）
VERSION / SHA256SUMS                版本与校验和
```

## 7. 「装完给出的连接串 + 二维码」怎么验

改 `install-signaling.sh` / `connect-qr.py` 之后跑这一条（不需要 root、不需要扫码器、
不需要真的服务器，临时证书全部落在 mktemp 目录并自动删除）：

```bash
bash tools/deploy/aws-ubuntu22/test-connect-string.sh
# 期望：test-connect-string: PASS（14 项）
```

它钉的是：dry-run 同时给出服务器串、连接串、二维码；二维码内容 = 服务器串（与直接编码
同一个串的结果逐字符相同）；`--print-connect` 的端口跟单元的 `-listen` 走、主机名跟证书
SAN 走；配置读不出来时**拒绝打印**而不是猜默认值。

二维码「能不能被真的扫出来」不是这条测试能证明的：它用 zxing-cpp 把终端字符图还原成位图
再解码，证据记在 `docs/signaling-deploy-runbook.md` §13。
