# `pki/` —— 客户端内置的签名 manifest 与验签公钥

这两个文件是**公开物**（公钥 + 签名），要随客户端一起发；签名私钥永远不进仓库。

| 文件 | 内容 | 谁消费 |
|---|---|---|
| `manifest.json` | 签名后的端点配置：`host` / `port` / `pins` + `version` / `valid_from` / `valid_until` / `signing_key_id` / `signature` | 客户端（Android `assets/endpoint.manifest.json`、桌面 `assets/manifest/endpoint.manifest.json`），启动时验签 |
| `manifest-pub.pem` | 对应的 P-256 验签公钥（SPKI PEM） | 三端内置到 `TrustKeys` / `kProductionKeys` / `productionKeys()`（`key_id = nycd-prod-2026b`） |

当前值（2026-12-19 第二次签发）：

```
key_id      : nycd-prod-2026b（指纹 4f897f560fb8bba4）
version     : 20261219
endpoint    : 100.27.204.28:8443
pins        : b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f
valid_from  : 2026-12-18T00:00:00Z
valid_until : 2029-03-02T08:13:25Z
```

`pins` 是信令服务**签发 CA** 的 SPKI SHA-256（见 `docs/endpoint-config.md` §1.1），不是叶子。
2026-12-19 的签发只换了签名密钥与 `version`，地址、pin、有效期都没变（证书与 pin 逐一比对过线上服务）。

**为什么没有 `session_pins`**：会话通道（P2P 媒体/键鼠）对端是 Windows 宿主，它的会话证书是
**进程内一次性自签**，每次启动都换，没有可写进 manifest 的稳定 pin。客户端按宿主上报/`--enroll-session-pin`
处理。等宿主侧改成固定 PFX（运维部署的身份）之后，再把它的 pin 写进 `session_pins`——那时也要重签 manifest。

## 验签（任何人都能复核，不需要私钥）

```bash
cd server/signaling
go run ./cmd/manifesttool verify \
  --manifest ../../pki/manifest.json \
  --key-id nycd-prod-2026b \
  --pub ../../pki/manifest-pub.pem
# OK key_id=nycd-prod-2026b fingerprint=4f897f560fb8bba4 version=20261219 host=100.27.204.28 port=8443 pins=1
```

三端各自还有一条"内置公钥能验通这份产物"的用例：

- Go：`server/signaling/internal/manifesttrust/keys_test.go`（`TestBuiltinKeysVerifyPublishedManifest`）
- Android：`BundledManifestTest`（asset 与 `pki/manifest.json` 逐字节相同 + 用 `TrustKeys` 验签）
- 桌面：`apps/desktop_ui/test/bundled_manifest_test.dart`

## 轮换

| 变化 | 要做什么 | 客户端 |
|---|---|---|
| 换叶子证书（同一 CA） | 不用动 manifest（`pins` 钉的是 CA） | 零动作 |
| 换签发 CA / 换地址 / 换端口（= 换 pin） | 用**同一把签名私钥**重签 manifest（`version` 递增）→ 更新仓库 `pki/manifest.json` → 发版 | 重新发版 |
| 换签名私钥（泄露/丢失/离职/定期） | 新 `key_id` + 新公私钥；仓库同时更新 `manifest.json` 与 `manifest-pub.pem`；**客户端必须先内置新公钥** | 必须发版 |
| manifest 到期（2029-03-02） | 重签并把 `valid_until` 往后推 | 重新发版（或提前留出远窗） |

重签命令（打包机上；私钥目录可覆盖，默认 `dist/signaling-secrets/`）：

```bash
bash tools/deploy/aws-ubuntu22/gen-server-cert.sh --hosts 100.27.204.28,127.0.0.1,localhost --port 8443
# 若证书没变，只想要新 version：改 manifest.unsigned.json 的 version 后
cd server/signaling
go run ./cmd/manifesttool sign --key <私钥> --in <unsigned.json> --out ../../pki/manifest.json
cp <...>/manifest-pub.pem ../../pki/manifest-pub.pem
```

**重签后必须同步三处消费方**（否则三端各信一份旧身份）：

```bash
cp pki/manifest.json apps/android/app/src/main/assets/endpoint.manifest.json
cp pki/manifest.json apps/desktop_ui/assets/manifest/endpoint.manifest.json
```

## 私钥（诚实记录）

签名私钥**不进仓库、不进部署包**，权威位置是本开发机的：

```
D:\CapyData\keys\pin-manifest\nycd-prod-2026b.key   （PEM PKCS#8，0600）
D:\CapyData\keys\pin-manifest\nycd-prod-2026b.pub.pem
D:\CapyData\keys\pin-manifest\README.md
```

**上一把 `nycd-prod-2026a` 的私钥已丢失**（原记录位置 `dist/signaling-secrets/` 在本机已不存在）。
它无法再签发任何文档，因此三端内置表里都**删掉了**这把公钥——留一把签不出新文档的公钥只会多一条
没人能轮换的信任路径。已发布的老客户端不受影响，但两端形态不同：Android 老版本带着旧 key 与旧的内置
manifest（version 20261128）；桌面老版本的公钥表本来就是空的（一直在红字 + TOFU 状态）。

这把私钥是**端点身份的根信任**：泄露或丢失的影响不是"连不上"，而是「攻击者可以签一份
`endpoints[0]` 指向自己、`pins` 指向自己证书的 manifest，客户端照信」。处置按上表第三行：
新 `key_id`、重新内置公钥、发版。正式做法是把它移到离线介质/KMS，本机只留公钥与签名。
