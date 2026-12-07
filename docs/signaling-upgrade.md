# 信令服务器远程升级（升级清单契约 v1）

两类部署、同一份清单：**Linux（systemd）** 与 **手机端服务器（Android App + 四个 Go 二进制）**。
本文是 `internal/upgrademanifest` / `internal/upgradeapply` 与
`apps/android_server/.../core/UpdateManifest.kt` 的契约，两侧的拒绝原因码逐字相同。

状态（2026-12-07，第二批）：

| 能力 | Linux | Android |
|---|---|---|
| 清单解析 + 签名/指纹校验 | 已实现（`nycdesk-upgrade --check`） | 已实现（纯函数） |
| 下载 → 校验 → 原子替换 → 重启 → 健康检查 → 回滚 | 已实现（`--apply` / `--recover`） | 已实现（下载 → 校验 → `PackageInstaller`） |
| 无人值守定时升级（systemd timer） | **未交付**：单元文件不在本批，启用方式见 §2.5 | 不适用（需要用户点安装） |
| 发布证书钉表 | 不适用 | 代码里可填，当前为空 = 通道关闭 |

## 0. 清单与产物放哪：入口 8443 自己托管

发布 = **把清单和产物丢进一个目录**：

```bash
# 服务器上（单元已带 -upgrade-dir /var/lib/nycdesk/upgrade）
sudo install -d -m 0750 -o root -g nycdesk /var/lib/nycdesk/upgrade
sudo install -m 0644 manifest.json /var/lib/nycdesk/upgrade/manifest.json
sudo install -m 0644 nycdesk-server-0.5.0-linux-amd64.tar.gz /var/lib/nycdesk/upgrade/
```

`muxd -upgrade-dir <dir>` 把 `/upgrade/<file>` 以静态文件返回：

- 挂在**未命中传输前导**的中继分支上（HTTP 请求以 `GET ` 开头、中继前导以
  `NYCDESK-RELAY/1` 开头），TLS 与中继的分流规则一个字没改；
- 只接受 `GET`（`HEAD`/`POST` 一律 405）；
- 防目录穿越：`..`、绝对路径、反斜杠、编码后的 `..`、**符号链接逃逸**都会被拒
  （`internal/muxd/upgrade.go`，每条都有测试）；
- 内容类型按扩展名；`manifest.json` 带 `Cache-Control: no-store`（缓存一份旧清单会让
  "检查更新"与发布状态不一致）；
- 目录不存在时入口照常启动，只是 `/upgrade/*` 返回 404（没发布过版本的服务器不必为此起不来）。

不另开 nginx、不另开端口：多一个对外服务就多一份要被审计的东西，而它要干的只是发文件。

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
- 字段顺序是字面量（表里那一份），不是排序代码；签发与验签走同一个函数生成。
- `signature` 自己不参与签名；换签名不改变被签字节。
- 未知字段：Go 侧**拒绝**（让"加字段必须升 schema"可执行），Android 侧忽略
  （Android 的信任根不是清单签名，见 §4）。

### 1.2 密钥与托管

一条命令生成私钥 + 公钥 PEM（`gen-key --pub-out`，不用再手工 hex→DER→PEM）：

```bash
cd server/signaling
go run ./cmd/manifesttool gen-key --out nycd-upgrade-2026a.key \
    --key-id nycd-upgrade-2026a --pub-out nycd-upgrade-2026a.pub.pem
```

- 签名私钥只存在于签发机（0600），**不进部署包、不上服务器**。
- 验签公钥 `upgrade-pub.pem` 随部署包装到 `/opt/nycdesk/signaling/pki/upgrade-pub.pem`
  （`install-signaling.sh` 负责；已上线那台是手工放的，key_id `nycd-upgrade-2026a`）。
- 签发与复核：

```bash
go run ./cmd/manifesttool upgrade-sign --key nycd-upgrade-2026a.key \
    --in dist/upgrade/manifest.unsigned.json --out dist/upgrade/manifest.json \
    --key-id nycd-upgrade-2026a
go run ./cmd/manifesttool upgrade-verify --manifest dist/upgrade/manifest.json \
    --key-id nycd-upgrade-2026a --pub dist/upgrade/upgrade-pub.pem \
    --platform linux-amd64 --version 0.4.0
```

`upgrade-sign` 签完立刻自验；`upgrade-verify` 在任意一台有 Go 的机器上复核（不需要服务器）。
`build-upgrade-bundle.sh` 把"打 tarball + 填 sha256/size + 签名 + 逐平台复核"串成一条命令：

```bash
bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh \
  --package dist/signaling-deploy --version 0.5.0 \
  --base-url https://signal.example.com/upgrade --min-from 0.4.0 \
  --key /secure/nycd-upgrade-2026a.key --key-id nycd-upgrade-2026a
```

## 2. Linux 端

### 2.1 版本号从哪来

- 仓库根 `VERSION` 是唯一真源（当前 `0.4.0`）。`build-deploy.sh` 校验它是 semver，
  用 `-X main.version=` 注入 `signaling-linux` / `muxd` / `nycdesk-relay` / `nycdesk-upgrade`。
- 四个二进制都支持 `--version`，输出 `<名字> <版本>`。这一条**在任何其它参数之前**处理：
  升级工具正是在"服务可能已经装坏"的场景下来问它。
- 手工 `go build` 的二进制版本是 `dev`，升级工具会报 `unversioned_component` 并拒绝。

线上那台已于 2026-12-07 用带版本号的部署包重装过：三个服务都报 `0.4.0`。

### 2.2 `--check`

```bash
/opt/nycdesk/signaling/bin/nycdesk-upgrade --check \
  --manifest https://<入口地址>/upgrade/manifest.json \
  --pub /opt/nycdesk/signaling/pki/upgrade-pub.pem \
  --key-id nycd-upgrade-2026a \
  --channel prod
```

一屏三行，正是运维核对时要看的：

```
current_version=0.4.0                 # 本机（三个组件必须一致）
manifest_version=0.5.0 channel=prod platform=linux-amd64
upgrade_available=yes                 # no = 已是最新
```

退出码：

| 码 | 含义 | 脚本该做什么 |
|---|---|---|
| 0 | 已是最新 / 成功 | 什么都不做 |
| 10 | 有新版本（`--check`） | 告警或升级 |
| 1 | 网络 / 本机 IO（`manifest_unreachable` 等） | 可重试 |
| 2 | 参数错误 | 改配置 |
| 3 | 清单或策略拒绝（签名/回退/平台/渠道/`min_from`/`unversioned_component`/`mixed_versions`） | 叫人，不要重试 |
| 4 | `--apply` 失败但**已回滚**且旧版本健康 | 看日志，可重试一次 |
| 5 | `--apply` 失败且回滚失败 / 回滚后仍不健康 | 立刻人工 |
| 6 | 有未完成的升级（journal 非终态） | 先 `--recover` |

**签名错误与网络错误是不同码**：把前者洗成后者，运维会去查一台没坏的发布机。

### 2.3 组件版本必须一致

`signaling` / `muxd` / `relay` 分别 `--version`，不一致时报 `mixed_versions` 并拒绝 ——
混合版本是"有人手工 scp 过一个二进制"的既成事实，继续自动升级只会让现场更难还原。

### 2.4 `--apply`（事务升级）

```bash
sudo /opt/nycdesk/signaling/bin/nycdesk-upgrade --apply --manifest … --pub … --key-id …
```

执行顺序（`internal/upgradeapply`）：

1. 取清单、验签、选平台、比版本（与 `--check` 同一段判定）；有未完成升级先拒（码 6）；
2. 下载到 `<install-dir>/upgrade/staging-<版本>/`，边下边算：**先比 size 再比 sha256**；
3. 解包并用**包内 `SHA256SUMS`** 逐个核对成员（清单元数据只覆盖 tarball 本身）；
4. 逐文件比较内容：已一致的不替换、不重启（同一版本重跑不会断会话）；
5. 原子替换：先把旧文件 `rename` 进 `upgrade/rollback/<版本>/`，再把新文件 `rename` 到位。
   同一次 `rename` 之间是唯一的"目标可能不存在"窗口，**每次 rename 后都写 journal**；
6. 只重启真的换过文件的单元（`systemctl restart nycdesk-{signaling,muxd,relay}`）；
7. 健康检查（默认等 30s，1s 一次）：
   - `GET http://127.0.0.1:8444/healthz` → 200；
   - 入口 TCP 可连（8443）；
   - 中继前导：发 `NYCDESK-RELAY/1 host healthcheck invalid-token`，回 `ERR bad_token` 即活着
     （错误码是**预期结果**：说明监听、分流、前导解析三层都活着，而 `OK` 需要一个真票据）；
8. 任一步失败 → 整批回滚（文件 `rename` 回去 + 重启旧版本 + 再健康检查）：
   - 回滚成功且旧版本健康：退出码 **4**，journal 记 `rolled_back`；
   - 回滚失败或回滚后仍不健康：退出码 **5**，journal 记 `rollback_failed`，**必须人工**。

`--allow-downgrade` 只影响"清单版本低于当前"这一条，签名/平台/渠道/回滚失败照样拒绝；
**不存在**"校验失败也装"的开关。

#### 半升级态（断电 / 被 kill）

`<install-dir>/upgrade/journal.json` 记录 `version`、`phase`、每个文件的旧位置。
任何非终态（`staging` / `swapping` / `swapped` / `restarted`）都表示上次没走完：

- `--check` 会打印 `PENDING: … phase=…` 并返回 **6**（此时拉清单没有意义）；
- `--apply` 同样拒绝（6）；
- `sudo nycdesk-upgrade --recover` 把文件放回旧版本、重启、健康检查；成功记 `rolled_back`。
  `rollback_failed` 的现场只能人工核对（工具不会再动文件）。

回滚点只保留最近一版（`upgrade/rollback/<版本>/`），更早的会被清理：小磁盘吃满会伪装成
"构建中途失败"（本仓库踩过）。

### 2.5 为什么没有无人值守定时升级

接入方式本来选 systemd timer（而不是 `--interval` 常驻：每天一次的动作不值得一个常驻进程，
也不该在重启自己时纠缠）。**本批没有交付 timer 单元**：启用它就等于授权无人值守的重启，
而重启会断掉所有在线会话。要做的话，单元内容就是一条 `--apply` 加 `Restart=no`，
由运维显式 `systemctl enable --now nycdesk-upgrade.timer`；在那之前升级由人执行。

## 3. 手机端（Android）

服务器是四个 Go 二进制（`muxd` / `signaling` / `relay` / `devcert`），以 `lib*.so` 形式从
`nativeLibraryDir` exec。**它们不单独升级**：与 APK 同版本发布，跟着 App 一起换。

### 3.1 判定（纯函数）

```kotlin
val (manifest, rejection) = UpdateManifests.parse(json)
val check = UpdateManifests.evaluate(manifest!!, BuildConfig.VERSION_NAME, platform, "prod")
```

`platform` = `UpdateManifests.platformForAbis(Build.SUPPORTED_ABIS)`
（`arm64-v8a` → `android-arm64`，否则 `armeabi-v7a`/`armeabi` → `android-armv7`）。

### 3.2 完整流程（`core/UpdateFlow.kt`）

1. 钉表为空 → 直接拒绝（`no_pinned_release_cert`），**不下载**；
2. 拉清单 → 解析 → 版本/平台/渠道判定（回退、太旧都拒绝，不浪费流量）；
3. 下载产物 → 写缓存文件；
4. 用 `PackageManager.getPackageArchiveInfo(..., GET_SIGNING_CERTIFICATES)` 读签名证书
   SHA-256（不自己解 APK Signing Block：那是"看起来验过"的高发区）；
5. 先比签名指纹、再 size、再 sha256（`ApkUpdateVerifier`）；
6. 全部通过才交给 `PackageInstaller`（`UpdateInstaller` + `PackageInstallerSessionFactory`）。

失败原因码：`manifest_malformed` / `manifest_unreachable` / `channel_mismatch` /
`platform_mismatch` / `version_regression` / `too_old_to_upgrade` / `bad_sha256` /
`bad_signature` / `no_pinned_release_cert` / `size_mismatch` /
`install_session_failed` / `install_write_failed` / `install_commit_failed`。
每条在 `UpdateTexts` 里有一句不同的用户文案（"校验不过"与"网络不好"处置不同）。

### 3.3 安装：必须用户点一次

普通 App **无法静默安装**。`PackageInstaller` 的确认界面由系统弹出：

- `STATUS_PENDING_USER_ACTION` 携带的 Intent 必须由 `UpdateInstallReceiver` `startActivity`
  打开 —— 不打开的话，`commit()` 之后什么都不会发生（用户看到"点了没反应"）；
- **不调用** `setRequiresUserAction(false)`：它要求 `INSTALL_PACKAGES`，普通 App 传了也会被
  忽略；写了反而让后来的人以为这里在静默安装；
- 需要 `REQUEST_INSTALL_PACKAGES`（API 26+），用户还要在设置里允许"安装未知应用"；
- `versionCode` 必须递增，否则系统拒绝（`INSTALL_FAILED_VERSION_DOWNGRADE`）。

### 3.4 发布证书钉表怎么填

```bash
# 从 release APK 直接读（需要 SDK build-tools 的 apksigner）
apksigner verify --print-certs app-release.apk | grep "SHA-256"
# 或者从证书文件算（与上面同一算法）
go run ./cmd/manifesttool release-cert --cert release.pem
```

把输出的 64 位小写 hex 填进 `ApkUpdatePolicy.pinnedSignerSha256`。

**2026-12-07 已填**（正式发布证书 `nycdesk-release.jks`，别名 `nycdesk`）：
`eaec04c8…d29ca6`。填入时用 `apksigner verify --print-certs` 对**真实 release APK** 独立复核过一次
——第一次手工转录把 `EA:EC:04:C8` 抄成了 `eaecc404`，就是这个复核发现的。

签名配置只从环境变量 `NYCDESK_KEYSTORE_PROPERTIES` 指向的 properties 读（键：
`storeFile`/`storePassword`/`keyAlias`/`keyPassword`）。**变量没设时 release 包未签名并打警告，
不会退回 debug 签名**；密钥与密码不进仓库、不进构建产物目录。`versionCode` 由
`buildSrc/NycdVersion.kt` 从 `VERSION` 推导（`major*10000+minor*100+patch`）。

`ApkUpdatePolicy` 为空集合时仍然拒绝（`no_pinned_release_cert`）——这条 fail-closed 规则由
注入空集合的单测钉住，与"现在有值"无关。

## 4. 两侧信任模型不一样（读到这里别跳过）

| | Linux | Android |
|---|---|---|
| 信任根 | 清单签名（P-256 公钥随包安装） | APK 签名证书指纹（系统强制，钉在 App 里） |
| 谁验清单 | `nycdesk-upgrade`，验签失败即拒绝 | 只解析，不验签：清单改不了"谁签的包" |
| 能挡住"清单与产物一起被换"吗 | 能（签名覆盖 sha256） | 能（签名证书指纹） |
| 降级 | `--allow-downgrade` 显式允许 | 系统层面基本不可行（versionCode 必须递增） |

所以 Linux 侧"未知字段拒绝、签名错拒绝"，Android 侧"未知字段忽略、必须有签名证书指纹"，
不是两条口径打架，而是两条链上各自唯一能端到端验证的东西不同。

## 5. 发布一个版本（检查清单）

1. 改 `VERSION`（semver）与 `apps/android_server` 的 `versionCode`；
2. `bash tools/deploy/aws-ubuntu22/build-deploy.sh`（两个架构；`VERSION` 文件里带 `app_version`）；
3. `bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh …`（tarball + 签名清单 + 复核）；
4. 把产物与 `manifest.json` 放进服务器的 `/var/lib/nycdesk/upgrade/`（muxd 直接托管）；
5. 在服务器上跑 `--check`：**0 或 10 才是对的**，3 说明清单/签名/版本有问题；
6. `--apply` 由人执行；失败看退出码 4（已回滚，可重试）还是 5（人工）；
7. 手机端：用户点"检查更新" → 下载校验 → 系统安装界面点一次"安装"。
