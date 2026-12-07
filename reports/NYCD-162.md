# NYCD-162 信令服务器远程升级（第一批：清单契约 + Linux `--check` + Android 校验纯函数）

## Outcome

交付了「一份签名清单、两条可验证路径」的第一批，**没有**任何会动线上服务或手机的动作。

### 1. 升级清单契约（两侧同码）

- `server/signaling/internal/upgrademanifest/manifest.go`
  - `Parse`（:296）严格结构校验：schema=1、channel=prod|beta、semver、UTC 秒精度
    `released_at`（比现在晚 24h 以上视为发布机时钟跑飞）、`min_from_version ≤ version`、
    平台白名单、每平台唯一、url 必须 https、sha256 64 位小写、size>0。
  - `Verify`（:502）验签顺序：结构 → 公钥表 → 作废线 → ECDSA。域分隔前缀
    `NYCDESK-UPGRADE-MANIFEST-v1\0`（:37），与 pin manifest 的前缀不同 —— 同一把密钥为
    两类文档签的字不能互相顶用。
  - `Evaluate`（:549）策略判定：渠道、平台、版本回退（`ErrVersionRegression`）、
    `min_from_version`（`ErrTooOldToUpgrade`）；同版本返回 `Upgrade=false` 而不是错误。
  - `Artifact.Verify`（:230）产物校验：**先 size 后 sha256**，截断的下载报
    `ErrSizeMismatch`，篡改报 `ErrBadSHA256`。
- 签名数学抽成 `internal/ecdsasig`（DER + 低 S），pin manifest 改为共用同一份；
  JSON 字符串转义抽成 `internal/jsonwriter`，两套规范化器共用。
- `manifesttool upgrade-sign` / `upgrade-verify`：签发时自验，签完可在任意一台有 Go 的
  机器上复核（含「按给定已安装版本会得出什么结论」）。

### 2. Linux 端 `--check` 可用

- `server/signaling/cmd/nycdesk-upgrade` + `internal/upgradecmd`（`Main` :270，退出码
  `0/10/1/2/3`，`classify` :356 把「网络可重试」与「策略拒绝」分开）。
- 版本号唯一真源：仓库根 `VERSION`（当前 `0.4.0`）→ `build-deploy.sh:71` 校验 semver →
  `-X main.version=` 注入 `signaling-linux` / `muxd` / `nycdesk-relay`（:144-149）；
  三者都支持 `--version`，薄壳在任何其它参数之前处理。手工构建的 `dev` 会被
  `unversioned_component` 拒绝。
- 三个组件版本必须一致（`commonVersion` :125）；混合版本报 `mixed_versions` 并拒绝。
- 部署包：`build-deploy.sh` 现在产出 `bin/nycdesk-upgrade-linux-{amd64,arm64}`，
  `VERSION` 文件带 `app_version`；`install-signaling.sh:583-592` 把工具装进
  `bin/nycdesk-upgrade`（root:root）并把 `pki/upgrade-pub.pem` 装到 `pki/`。

本地端到端（Windows 上真跑，不是单测）：

```
$ nycdesk-upgrade --check --manifest … --platform linux-amd64
current_version=0.4.0
  muxd 0.4.0 / relay 0.4.0 / signaling 0.4.0
manifest_version=0.5.0 channel=prod platform=linux-amd64
upgrade_available=yes                      exit=10
已最新（组件报 0.5.0）                      exit=0
改清单 1 字节 sha256 → REFUSED: 签名校验失败 exit=3
清单不存在           → manifest_unreachable exit=1
```

### 3. Android 端纯函数与测试

- `apps/android_server/.../core/UpdateManifest.kt`：`parse`（:99，未知字段忽略、其余严格）、
  `parseVersion`（:147，含前导零与预发布优先级）、`platformForAbis`（:166）、
  `evaluate`（:178，渠道/平台/回退/min_from）。
- `core/ApkUpdateVerifier.kt`：`verify`（:44）先比签名证书指纹、再 size、再 sha256；
  `ApkUpdatePolicy.pinnedSignerSha256`（:19）当前是**空集合**（本仓库没有 release
  keystore），空集合语义 = 更新通道关闭（`no_pinned_release_cert`），不是"只比 sha256"。
- 拒绝原因码与 Linux 侧同名同字：`bad_sha256` / `bad_signature` / `version_regression` /
  `manifest_unreachable` / `platform_mismatch` / `too_old_to_upgrade` /
  `no_pinned_release_cert`（+ `size_mismatch`）。
- **如实说明**：普通 App 无法静默安装。第二批的安装要走 `PackageInstaller` /
  `ACTION_INSTALL_PACKAGE`，用户在系统界面点一次确认；只有 device-owner/系统应用能静默，
  我们不是。API 26+ 还需 `REQUEST_INSTALL_PACKAGES` 与"允许安装未知应用"。

### 4. 文档

- 新 `docs/signaling-upgrade.md`：清单字段表、签名范围、密钥与托管、`--check` 用法与退出码、
  第二批 `--apply` 的事务设计（临时目录 → 原子 rename → restart → 健康检查 → 回滚）、
  为什么选 systemd timer 而不是 `--interval`、Android 信任模型、发布检查清单。
- `docs/signaling-deploy-runbook.md` 新增 §4.1（指向新工具，并写明**线上第一次 check
  必然得到 3**：早于本批的二进制没有 `--version`）。
- `tools/deploy/aws-ubuntu22/pki-README.md` 增 `upgrade-pub.pem` 一行。

### 验证数字（本分支树，2026-12-07）

| 项 | 结果 |
|---|---|
| `go vet ./... && go test ./... -race -count=1`（signaling） | 全部 ok（含 `upgrademanifest` / `upgradecmd`） |
| ingress `go vet` + `go test` | 全部 ok |
| `apps/android_server` `:app:testDebugUnitTest --rerun-tasks --offline` | **109 / 0 / 0**（HEAD 上 89 条 @Test，新增 20 条） |
| `apps/android` `:app:testDebugUnitTest --rerun-tasks` | **973 / 0 / 3**（与基线一致，未下降） |
| `runall.py` | **10/10 PASS**；`ok=true, partial=false` |
| dup | **18943 / 19476，headroom 533**，ratio 1.459%（基线 18695/19253/558；本批 +248 dup token，已抽公共段：`ecdsasig`、`jsonwriter`、`upgradetest`） |
| rules_guard | 重签 lock（why 写在 `rules_guard.py --update-lock` 与提交信息里；阈值未改） |
| `runall.py --selftest` | **44/44 DETECTED** |
| `gen.py --check` | 12 files up to date（schema_rev=25） |
| 部署包 | `build-deploy.sh --arch amd64` 成功，含 `nycdesk-upgrade-linux-amd64`；`VERSION` 带 `app_version=0.4.0` |

### 红→绿原文（每条新断言都先让它红过，再复原）

```
### 红证 1 把版本回退改成静默不升级
    manifest_test.go:317: 必须报 ErrVersionRegression，实际：<nil>
--- FAIL: TestEvaluatePolicy
### 红证 2 跳过签名校验
    manifest_test.go:192: 内容被改必须报 ErrBadSignature，实际：<nil>
    manifest_test.go:209: 别人的签名必须报 ErrBadSignature，实际：<nil>
### 红证 3 去掉 https 校验
    manifest_test.go:278: url 不是 https：必须报 ErrMalformed，实际：<nil>
### 红证 4 产物摘要不比
    manifest_test.go:380: 篡改字节必须报 ErrBadSHA256，实际：<nil>
### 红证 5（Kotlin）不比对签名证书指纹
ApkUpdateVerifierTest > 签名证书不在钉住集合里时拒绝 FAILED
ApkUpdateVerifierTest > 没有签名信息时拒绝 FAILED        9 tests, 2 failed
### 红证 6（Kotlin）同版本当成可升级
UpdateManifestTest > 同版本是已最新而不是错误 FAILED     11 tests, 1 failed
### 复原后
ok nycdesk/signaling/internal/upgrademanifest / upgradecmd
BUILD SUCCESSFUL（android_server 109/0/0）
```

## PR

无 PR、未 push（遵守 CREW.md：用户明确暂不同步 GitHub）。

- 分支：`feat/NYCD-162-remote-upgrade`
- head sha：见提交（`git -C <worktree> log -1`；worktree 在 `C:\Users\DHL\.capy\work\nycd162\repo`）

## 合并注意（2026-12-07 收尾时 main 已前进 8 个提交）

本分支基于 `f0ca1369`；收尾时 `main` 已到 `4de34c77`（NYCD-160 等 8 个提交）。
与本批改动**重叠的文件只有三个生成物**：`reports/stage-b-metrics.md`、
`tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json` —— 源码零冲突。

合并后**不要**直接取任何一侧的 dup 基线：在合并后的树上跑
`python tools/ci/dupcheck.py --update-baseline` →
`python tools/ci/rules_guard.py --update-lock --why "…"` → `python tools/ci/runall.py`，
以新树的实测值为准（本报告的 18943/19476/533 只对应本分支的树）。

## Needs

按任务书边界，以下留到第二批，**需要 Captain 确认后再动**：

1. **`--apply` 事务**（下载 → 校验 → 原子 rename → `systemctl restart` → 健康检查 → 失败回滚）
   与 systemd timer 单元。设计已写进 `docs/signaling-upgrade.md` §2.4；事务核心打算用注入的
   runner/健康检查在临时目录里做单测（假 systemd 脚本），不碰线上。
2. **Android 安装拉起**（`PackageInstaller` + `REQUEST_INSTALL_PACKAGES`）与"检查更新"入口。
3. **信任值由谁给**：Android release keystore 的证书 SHA-256 指纹（没有它更新通道永远关闭）
   与 Linux 升级签名密钥 `nycd-upgrade-2026a` 的持有人。这两项不解决，第二批写完也开不了更新。
4. **线上第一次升级需要一次人工重装**（现有二进制没有 `--version`，`--check` 会报
   `unversioned_component`）。要一个时间窗。

## Cost

约 1.2 小时，单线程（无子代理）。新增 ~2.9k 行（含测试与文档）；dup 已抽公共段后 +248 token。

## Lesson

- **「版本」本身是这次最容易漏的前提**：升级判定依赖可比较的版本号，而已部署的二进制根本
  没有版本号。设计里如果没有「第一次必须人工重装」这一条，第一批交付就会看起来全绿、
  线上却永远得到 3。文档里把这条写成显式事实，而不是让下一个人现场猜。
- 同一个"校验"在不同端能验证的东西不一样：Linux 能验清单签名（公钥随包安装），
  Android 只能验 APK 签名证书（清单可以来自被劫持的 CDN）。把两侧写成同一套逻辑
  （"Android 也验清单签名"）会得到一个没有信任锚的检查 —— 绿，但挡不住任何人。
- dup 门禁这次从 558 掉到 27（黄）才被迫抽公共段：新代码第一次写就把 `ecdsasig` /
  `jsonwriter` / `upgradetest` 抽出来是更便宜的顺序，而不是先写两份再合并。
