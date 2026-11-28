# 部署包的证书目录（tls/）

由 `gen-server-cert.sh` 填入。**这些文件是"这个部署对外的身份"**，换掉任何一个都可能
让所有客户端连不上（pin 变了），所以它们不随重新打包而重新生成。

| 文件 | 内容 | 权限 | 用途 |
|---|---|---|---|
| `server.pem` | **叶子 + 签发 CA**（叶子在前） | 0600 root:nycdesk | 服务端证书链；客户端要能拿到签发 CA 才能校验 pin |
| `server.key` | 叶子私钥（P-256） | 0600 root:nycdesk | 服务端私钥；**绝不进 git、不进聊天、不进工单** |
| `ca.pem` | 签发 CA（自签根 / 中间 CA） | 0644 | 客户端 `--tls-ca` 与安装脚本推导 pin 用 |
| `server.pin` | `ca.pem` 的 SPKI SHA-256（64 hex） | 0644 | **客户端要钉的值**；与 endpoint.json 的 `pins` 必须一字不差 |
| `server-leaf.pin` | 叶子的 SPKI SHA-256 | 0644 | 切换期旧客户端钉的值；审计用，不是下发值 |

为什么 pin 钉签发 CA 而不是叶子：叶子每 90 天换一次私钥，钉叶子等于每次续期都要给每台
客户端推新配置；钉签发 CA 之后续期对客户端零动作（D-053，见 `docs/endpoint-config.md` §1.1）。

手工核对（与服务端、客户端同一口径）：

```bash
openssl x509 -in ca.pem -noout -pubkey \
  | openssl pkey -pubin -outform DER \
  | openssl dgst -sha256 -hex
```

输出的 hex 必须等于 `server.pin` 与客户端 `endpoint.json` 里的 `pins[0]`。
