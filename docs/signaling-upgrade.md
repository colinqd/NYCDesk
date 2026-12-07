# 信令服务器远程升级（升级清单契约 v1）

两类部署、同一份清单：**Linux（systemd）** 与 **手机端服务器（Android App + 四个 Go 二进制）**。
本文是 `internal/upgrademanifest` 与 `apps/android_server/.../core/UpdateManifest.kt` 的契约，
两侧的拒绝原因码逐字相同，脚本可以直接按码分流。

第一批交付（2026-12-07）只有三样：清单契约与验签、Linux 端 `nycdesk-upgrade --check`、
Android 端**纯函数**判定（解析 / 版本 / 平台 / APK 摘要与签名指纹）。下载替换、systemd
重启、`PackageInstaller` 拉起安装都在第二批，本文把它们标成「第二批」。

## 0. 为什么不是"另起一套升级服务"

升级只读一个静态文件：`<https 主机>/upgrade/manifest.json` 与它引用的 tar.gz/apk。
信令服务器同机 nginx/caddy 的一个静态目录就够，不需要新端口、新协议、新守护进程。
理由：**能被攻破的东西越少越好**。一个「升级服务」本身要有认证、限流、审计，
而它要干的事不过是"发一个文件"。

## 1. 清单

```json
{
  "schema": 1,
  "channel": "prod",
  "version": "0.5.0",
  "released_at": "2026-12-07T00:00:00Z",
  "min_from_version": "0.4.0",
  "signing_key_id": "nycd-upgrade-2026a",
  "artifacts": [
    {
      "platform": "linux-amd64",
      "url": "https://signal.example.com/upgrade/nycdesk-server-0.5.0-linux-amd64.tar.gz",
      "sha256": "…64 位小写 hex…",
      "size": 10011136,
      "notes": "可选，纯展示，参与签名"
    }
  ],
  "signature": "…DER ECDSA 的 hex…"
}
```

| 字段 | 规则 |
|---|---|
| `schema` | 只认 `1`。加字段就升版本，两侧同时发布 |
| `channel` | `prod` / `beta`；请求渠道与清单不符即拒绝 |
| `version` | semver（`MAJOR.MINOR.PATCH[-pre][+build]`，build 不参与比较） |
| `released_at` | UTC 秒精度，必须能原样回写；比当前时间晚 24h 以上视为发布机时钟跑飞 |
| `min_from_version` | 低于它的部署必须先重装，不许自动升；高于 `version` 视为清单非法 |
| `artifacts[].platform` | `linux-amd64` / `linux-arm64` / `android-arm64` / `android-armv7`，每平台最多一条 |
| `artifacts[].url` | **必须 https** |
| `artifacts[].sha256` | 64 位小写 hex，必填 |
| `artifacts[].size` | 必须 > 0（挡住"空文件也算产物"） |
| `signature` | 对 `DomainPrefix + 规范化 JSON` 的 P-256 ECDSA 签名，低 S |

### 1.1 签名范围

```
NYCDESK-UPGRADE-MANIFEST-v1\0 + {"artifacts":[…],"channel":…,"min_from_version":…,
  "released_at":…,"schema":…,"signing_key_id":…,"version":…}
```

- 域分隔前缀与 pin manifest 的 `NYCDESK-PIN-MANIFEST-v1\0` **不同**：同一把密钥为两类
  文档签的字不能互相顶用。
- 字段顺序是字面量（表里那一份），不是排序代码；两侧（Go 签发/验签）走同一个函数生成。
- `signature` 自己不参与签名；换签名不改变被签字节。
- 未知字段：Go 侧**拒绝**（让"加字段必须升 schema"可执行），Android 侧忽略
  （Android 的信任根不是清单签名，见 §4）。

### 1.2 密钥与托管

- 签名私钥只存在于签发机（`dist/signaling-secrets/<key_id>.key`，0600），**不进部署包、不上服务器**。
- 验签公钥 `pki/upgrade-pub.pem` 随部署包安装到 `/opt/nycdesk/signaling/pki/upgrade-pub.pem`。
- 签发：

```bash
cd server/signaling
go run ./cmd/manifesttool gen-key --out nycd-upgrade-2026a.key --key-id nycd-upgrade-2026a
go run ./cmd/manifesttool upgrade-sign --key nycd-upgrade-2026a.key \
    --in dist/upgrade/manifest.unsigned.json --out dist/upgrade/manifest.json --key-id nycd-upgrade-2026a
go run ./cmd/manifesttool upgrade-verify --manifest dist/upgrade/manifest.json \
    --key-id nycd-upgrade-2026a --pub dist/upgrade/upgrade-pub.pem \
    --platform linux-amd64 --version 0.4.0
```

`upgrade-sign` 签完立刻自验；`upgrade-verify` 在任意一台有 Go 的机器上复核（不需要服务器）。

## 2. Linux 端

### 2.1 版本号从哪来

- 仓库根 `VERSION` 是唯一真源（当前 `0.4.0`）。`build-deploy.sh` 校验它是 semver，
  用 `-X main.version=` 把它注入 `signaling-linux` / `muxd` / `nycdesk-relay`。
- 三个二进制都支持 `--version`，输出 `<名字> <版本>`。这一条**在任何其它参数之前**处理：
  升级工具正是在"服务可能已经装坏"的场景下来问它。
- 手工 `go build` 的二进制版本是 `dev`，升级工具会报 `unversioned_component` 并拒绝 ——
  `dev` 与清单不在同一条版本线上，比较它没有意义。

### 2.2 `nycdesk-upgrade --check`

```bash
/opt/nycdesk/signaling/bin/nycdesk-upgrade --check \
  --manifest https://signal.example.com/upgrade/manifest.json \
  --pub /opt/nycdesk/signaling/pki/upgrade-pub.pem \
  --key-id nycd-upgrade-2026a \
  --channel prod
```

默认值就是线上布局（`--install-dir /opt/nycdesk/signaling`、
`--bin-muxd /opt/nycdesk/muxd`、`--bin-relay /usr/local/bin/nycdesk-relay`）。
`--manifest` 也接受本机路径（离线演练）：清单本身是运维显式给的，不是清单内容。

退出码：

| 码 | 含义 | 脚本该做什么 |
|---|---|---|
| 0 | 已是最新 / 检查通过 | 什么都不做 |
| 10 | 有新版本 | 告警或（第二批）升级 |
| 1 | 网络 / 本机 IO 问题（`manifest_unreachable` 等） | 可重试 |
| 2 | 参数错误 | 改配置 |
| 3 | 清单或策略拒绝（`bad_signature` / `version_regression` / `platform_mismatch` / `too_old_to_upgrade` / `unversioned_component` / `mixed_versions`） | 叫人，不要重试 |

**签名错误与网络错误必须是不同的码**：把前者洗成后者，运维会去查一台没坏的发布机。

### 2.3 组件版本必须一致

`signaling` / `muxd` / `relay` 三个组件分别 `--version`，三者不一致时报 `mixed_versions`
并拒绝 —— 混合版本是"有人手工 scp 过一个二进制"的既成事实，继续自动升级只会让
"哪个组件在哪一版"更难还原。

### 2.4 第二批：`--apply`

设计（实现前不动线上）：

1. 取清单、验签、选平台（与 `--check` 同一段判定）；
2. 下载到 `<install-dir>/upgrade/tmp/`，边下边算 sha256，**先比 size 再比 sha256**；
   sha256 不符即中止，临时文件删除，一个字节都不落到 bin/；
3. 解包到临时目录，逐个二进制校验（解包后仍以清单 sha256 为准，tar 只管打包）；
4. 原子替换：先 `rename` 当前二进制到 `<install-dir>/rollback/<旧版本>/`，再
   `rename` 新文件到原位（同一文件系统，rename 才是原子的；`cp` 不是）；
5. `systemctl restart nycdesk-signaling`（以及 muxd / relay，按实际改动）；
6. 健康检查：
   - hook 端口 `GET /healthz` 返回 200；
   - 对外端口可 TCP 连接；
   - 中继前导：发 `NYCDESK-RELAY/1 …`，回 `ERR bad_token` 即视为进程活着
     （错误码是**预期结果**：说明它读到了协议并拒绝了错误票据，比"连接被接受"强）；
7. 任何一步失败 → 从 `rollback/<旧版本>/` rename 回去 → 再 restart → 再健康检查 →
   写一行 `upgrade_failed reason=… rolled_back=true|false` 到 journald；
8. `--allow-downgrade` 只在"清单版本低于当前"这一条上生效，默认拒绝；
   **不存在**"校验失败也装"的开关。

接入方式选 **systemd timer**，不用 `--interval` 常驻：

- 一个每天跑一次的动作不需要一个常驻进程，更不需要它自己的重启策略、PID 与 fd 预算；
- timer 每次运行是一条独立的 journald 记录，`systemctl list-timers` 直接看到下次运行时间；
- 常驻模式会与"服务本身重启"互相纠缠（升级重启服务时把自己也重启了）；
- 定时单元的 `--apply` 默认**不启用**：启用它 = 授权无人值守的重启，而重启会断开所有
  在线会话（`docs/signaling-deploy-runbook.md` §4）。安装脚本只装单元、不 enable。

### 2.5 第一次升级的特殊情况

线上现状是**没有版本号**的旧二进制（构建早于本批）。所以第一次 `--check` 会得到
`unversioned_component`（退出码 3）——这是**正确**的：必须先用部署包手工重装一次，
让二进制带上版本号，之后才能交给升级工具。

## 3. 手机端（Android）

手机端的服务器是四个 Go 二进制（`muxd` / `signaling` / `relay` / `devcert`），以
`lib*.so` 形式从 `nativeLibraryDir` exec。**它们不单独升级**：与 APK 同版本发布，
跟着 App 一起换。理由：单独换 `.so` 要绕过系统的原生库校验，而且换到一半会留下
"App 是新版、服务器是旧版"的状态。

### 3.1 判定（已实现，纯函数）

```kotlin
val (manifest, rejection) = UpdateManifests.parse(json)
val check = UpdateManifests.evaluate(manifest!!, BuildConfig.VERSION_NAME, platform, "prod")
when (check) {
    is UpdateCheck.UpgradeAvailable -> … // 下载并校验，然后交给系统安装器
    is UpdateCheck.UpToDate -> …
    is UpdateCheck.Rejected -> …        // reason 见 §3.3
}
```

`platform` = `UpdateManifests.platformForAbis(Build.SUPPORTED_ABIS)`
（`arm64-v8a` → `android-arm64`，否则 `armeabi-v7a`/`armeabi` → `android-armv7`）。

### 3.2 APK 的信任根：发布签名证书指纹

- 钉的是**发布证书**的 SHA-256（证书 DER 的摘要，小写 hex，与
  `apksigner verify --print-certs` 同一算法），钉在 `ApkUpdatePolicy.pinnedSignerSha256`。
- **debug 包不参与**：debug 用调试密钥签，指纹不在钉住集合里，装上去也会被下一次更新拒绝。
- 本仓库当前**没有** release keystore，所以这个集合是空的 —— 空集合的语义是
  **更新通道关闭**（`no_pinned_release_cert`），不是"只比 sha256 就放行"。
  出发布包时填值，这是唯一的启用开关。
- 校验顺序：先签名指纹，再大小，再 sha256。先签名是因为它是唯一能挡住
  "清单与产物一起被换掉"的一关（sha256 只证明字节与某个清单一致，而清单可以来自被劫持的 CDN）。

### 3.3 拒绝原因码

与 Linux 侧同名的原因码逐字相同：
`manifest_malformed` / `manifest_unreachable` / `channel_mismatch` / `platform_mismatch` /
`version_regression` / `too_old_to_upgrade` / `bad_sha256` / `bad_signature` /
`no_pinned_release_cert`，另有 `size_mismatch`。

用户可见文案必须说清"是校验失败，不是网络问题"：`bad_signature` 的处置是"别装，找发布方"，
`manifest_unreachable` 的处置是"待会儿再试"。

### 3.4 安装（第二批）

- 普通 App **无法静默安装**。`PackageInstaller` 与 `ACTION_INSTALL_PACKAGE` 都会拉起系统
  确认界面，用户必须点一次"安装"。只有 device-owner / 系统应用（预装到 `/system/priv-app`
  并且持有 `INSTALL_PACKAGES`）才能静默；本 App 两者都不是，也不打算是。
- API 26+ 需要 `REQUEST_INSTALL_PACKAGES` 权限，且用户要在设置里允许"安装未知应用"。
- `versionCode` 必须递增，否则系统拒绝安装（INSTALL_FAILED_VERSION_DOWNGRADE）；
  版本回退在 Android 上不是"允许一下就能装"的事 —— 要重装。

## 4. 两侧信任模型不一样（读到这里别跳过）

| | Linux | Android |
|---|---|---|
| 信任根 | 清单签名（P-256 公钥随包安装） | APK 签名证书指纹（系统强制，钉在 App 里） |
| 谁验清单 | `nycdesk-upgrade`，验签失败即拒绝 | 只解析，不验签：清单改不了"谁签的包" |
| 能挡住"清单与产物一起被换"吗 | 能（签名覆盖 sha256） | 能（签名证书指纹） |
| 降级 | `--allow-downgrade` 显式允许（第二批） | 系统层面基本不可行（versionCode 必须递增） |

所以 Linux 侧"未知字段拒绝、签名错拒绝"，Android 侧"未知字段忽略、必须有签名证书指纹"，
不是两条口径打架，而是两条链上各自唯一能端到端验证的东西不同。

## 5. 发布一个版本（检查清单）

1. 改 `VERSION`（semver）与 `apps/android_server` 的 `versionCode`；
2. `bash tools/deploy/aws-ubuntu22/build-deploy.sh`（两个架构；`VERSION` 文件里带 `app_version`）；
3. 打包产物：`tar -czf nycdesk-server-<ver>-linux-<arch>.tar.gz -C dist/signaling-deploy bin/… VERSION`
   放到静态目录 `/upgrade/`；
4. 写 `manifest.unsigned.json`（两个 linux 平台 + 两个 android 平台，按本次发的是什么填）；
5. `manifesttool upgrade-sign` 签名 → `manifest.json`；
6. `manifesttool upgrade-verify --platform linux-amd64 --version <线上当前版本>` 复核结论；
7. 先在**一台**预发机上 `nycdesk-upgrade --check` 跑通（退出码 0 或 10，不是 3）；
8. 第二批之后：`--apply` 由人执行，观察 `healthcheck.sh` 与 journald 的 `upgrade_*` 行。
