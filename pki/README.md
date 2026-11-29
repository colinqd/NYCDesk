# `pki/` —— 客户端内置的签名 manifest 与验签公钥

这两个文件是**公开物**（公钥 + 签名），要随客户端一起发；签名私钥永远不进仓库。

| 文件 | 内容 | 谁消费 |
|---|---|---|
| `manifest.json` | 签名后的端点配置：`host` / `port` / `pins` + `version` / `valid_from` / `valid_until` / `signing_key_id` / `signature` | 客户端（Android assets / 桌面随包），启动时验签 |
| `manifest-pub.pem` | 对应的 P-256 验签公钥（SPKI PEM） | 客户端内置到 `TrustKeys`（`key_id = nycd-prod-2026a`） |

当前值（2026-11-28 首次生产部署）：

```
key_id      : nycd-prod-2026a
version     : 20261128
endpoint    : 100.27.204.28:8443
pins        : b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f
valid_from  : 2026-11-28T08:13:26Z
valid_until : 2029-03-02T08:13:25Z
```

`pins` 是信令服务**签发 CA** 的 SPKI SHA-256（见 `docs/endpoint-config.md` §1.1），不是叶子。

**为什么没有 `session_pins`**：会话通道（P2P 媒体/键鼠）对端是 Windows 宿主，它的会话证书是
**进程内一次性自签**，每次启动都换，没有可写进 manifest 的稳定 pin。客户端按宿主上报/`--enroll-session-pin`
处理。等宿主侧改成固定 PFX（运维部署的身份）之后，再把它的 pin 写进 `session_pins`——那时也要重签 manifest。

## 验签（任何人都能复核，不需要私钥）

```bash
cd server/signaling
go run ./cmd/manifesttool verify \
  --manifest ../../pki/manifest.json \
  --key-id nycd-prod-2026a \
  --pub ../../pki/manifest-pub.pem
# OK key_id=nycd-prod-2026a fingerprint=… version=20261128 host=100.27.204.28 port=8443 pins=1
```

## 轮换

| 变化 | 要做什么 | 客户端 |
|---|---|---|
| 换叶子证书（同一 CA） | 不用动 manifest（`pins` 钉的是 CA） | 零动作 |
| 换签发 CA / 换地址 / 换端口（= 换 pin） | 用**同一把签名私钥**重签 manifest（`version` 递增）→ 更新仓库 `pki/manifest.json` → 发版 | 重新发版 |
| 换签名私钥（泄露/离职/定期） | 新 `key_id` + 新公私钥；仓库同时更新 `manifest.json` 与 `manifest-pub.pem`；**客户端必须先内置新公钥** | 必须发版 |
| manifest 到期（2029-03-02） | 重签并把 `valid_until` 往后推 | 重新发版（或提前留出远窗） |

重签命令（打包机上，私钥在 `dist/signaling-secrets/`，不进仓库）：

```bash
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh --hosts 100.27.204.28,127.0.0.1,localhost --port 8443
# 若证书没变，只想要新 version：改 manifest.unsigned.json 的 version 后
cd server/signaling
go run ./cmd/manifesttool sign --key <私钥> --in <unsigned.json> --out ../../pki/manifest.json
cp <...>/manifest-pub.pem ../../pki/manifest-pub.pem
```

## 私钥（诚实记录）

签名私钥目前只存在于**这台开发机**的 `dist/signaling-secrets/nycd-prod-2026a.key`（0600，`/dist/` 已 gitignore，
不在仓库、不进部署包、不上服务器）。这是**过渡期状态**：设计上要求离线（`docs/pin-manifest.md` §9），
正式做法是把它移到离线介质/KMS，仓库只留公钥与签名。

在那之前请按「私钥可能在本机泄露」的风险对待：一旦怀疑泄露，按上表第三行处理——新 `key_id`、
重新内置公钥、发版，并把旧 `key_id` 写进客户端的作废表。
