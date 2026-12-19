# manifest 与验签公钥（pki/）

由 `gen-server-cert.sh` 填入。这一层解决的是「客户端怎么知道它拿到的 endpoint.json 是真的」，
与证书/pin（服务端身份）是两件事。

| 文件 | 内容 | 是否随部署包上线 |
|---|---|---|
| `manifest.unsigned.json` | 待签名 manifest（与 `endpoint.json` 同内容 + `signing_key_id`） | 可以（不含秘密） |
| `manifest.json` | 已签名 manifest（本机用 `manifesttool verify` 验过） | 可以（不含秘密） |
| `manifest-pub.pem` | manifest 验签公钥（P-256） | 可以；**必须内置进客户端**才会被接受 |
| `upgrade-pub.pem` | **升级清单**验签公钥（P-256，与上面那把不同的 key_id） | 可以；`install-signaling.sh` 装到 `/opt/nycdesk/signaling/pki/` |

manifest 签名私钥在 `SECRETS_DIR/<key_id>.key`（0600；当前权威位置
`D:/CapyData/keys/pin-manifest/`，见仓库 `pki/README.md`），**不在**部署包里，
也不应该出现在服务器上：签名是离线动作（`docs/pin-manifest.md` §9）。

三端客户端的内置公钥表已就位（`nycd-prod-2026b`）：Go 是
`server/signaling/internal/manifesttrust/keys.go` 的 `productionKeys()`，
Android 是 `net/TrustKeys.kt`，桌面是 `lib/src/trust/trust_keys.dart`。
换 `--key-id` 等于换信任锚——必须先让三端内置新公钥并发版，否则新 manifest 会被客户端拒掉。

验签（任何一台有 Go 的机器都能复核）：

```bash
cd server/signaling
go run ./cmd/manifesttool verify \
  --manifest ../../dist/signaling-deploy/pki/manifest.json \
  --key-id nycd-prod-2026b \
  --pub ../../dist/signaling-deploy/pki/manifest-pub.pem
```
