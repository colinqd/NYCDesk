# manifest 与验签公钥（pki/）

由 `gen-server-cert.sh` 填入。这一层解决的是「客户端怎么知道它拿到的 endpoint.json 是真的」，
与证书/pin（服务端身份）是两件事。

| 文件 | 内容 | 是否随部署包上线 |
|---|---|---|
| `manifest.unsigned.json` | 待签名 manifest（与 `endpoint.json` 同内容 + `signing_key_id`） | 可以（不含秘密） |
| `manifest.json` | 已签名 manifest（本机用 `manifesttool verify` 验过） | 可以（不含秘密） |
| `manifest-pub.pem` | manifest 验签公钥（P-256） | 可以；**必须内置进客户端**才会被接受 |
| `upgrade-pub.pem` | **升级清单**验签公钥（P-256，与上面那把不同的 key_id） | 可以；`install-signaling.sh` 装到 `/opt/nycdesk/signaling/pki/` |

manifest 签名私钥在 `dist/signaling-secrets/<key_id>.key`（0600），**不在**部署包里，
也不应该出现在服务器上：签名是离线动作（`docs/pin-manifest.md` §9）。

当前限制（必须知道，否则会误以为签名生效了）：生产构建的客户端内置公钥表是空的
（`server/signaling/internal/manifesttrust/keys.go` 的 `productionKeys()`），
空表语义是「本构建不接受任何签名 manifest」。所以现阶段客户端用的是 `endpoint.json`
里的 `pins`（未签名配置）；要把签名 manifest 变成真正的信任源，需要把
`manifest-pub.pem` 的 SPKI 内置进三端客户端并发版。

验签（任何一台有 Go 的机器都能复核）：

```bash
cd server/signaling
go run ./cmd/manifesttool verify \
  --manifest ../../dist/signaling-deploy/pki/manifest.json \
  --key-id nycd-prod-2026a \
  --pub ../../dist/signaling-deploy/pki/manifest-pub.pem
```
