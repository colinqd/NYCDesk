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

---

# 第二批（2026-12-07）：`--apply` 事务 · 入口托管 · Android 安装拉起

## 交付

### A. Linux 事务升级（`internal/upgradeapply`）

- `Apply`：下载 → **size→sha256**（`Artifact.Verify`）→ 解包并用**包内 `SHA256SUMS`** 逐个核对
  → 逐文件比较内容（一致则不替换/不重启）→ 旧文件 `rename` 进 `upgrade/rollback/<版本>/` →
  新文件 `rename` 到位 → 只重启换过的单元 → 健康检查（`/healthz` + 入口 TCP + 中继前导
  `ERR bad_token`，默认等 30s）→ 失败整批回滚 + 重启旧版本 + 再健康检查。
- **半升级态**：`<install-dir>/upgrade/journal.json` 每次 rename 后落盘（`staging` /
  `swapping` / `swapped` / `restarted` / `healthy` / `rolled_back` / `rollback_failed`）。
  `--check`/`--apply` 发现非终态即返回 **6** 并打印 `PENDING`；`--recover` 回滚并重启。
- `--version`：`nycdesk-upgrade` 自己也有（`-X main.version`，输出 `nycdesk-upgrade 0.4.0`），
  build-deploy 已注入。
- 退出码：沿用 0/10/1/2/3，新增 **4**（失败但已回滚且旧版本健康）、**5**（回滚失败或回滚后仍
  不健康 → 人工）、**6**（半升级态）。
- 发布侧：`tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh`（tarball + 包内 SHA256SUMS +
  待签清单 + 签名 + 逐平台 `upgrade-verify`）。

### B. 入口托管 `/upgrade/`（`server/ingress/internal/muxd/upgrade.go`）

- `muxd -upgrade-dir /var/lib/nycdesk/upgrade`：HTTP 请求落在**未命中传输前导**的中继分支上，
  再判一次"是不是 HTTP"；TLS/中继分流规则未改（有专门测试钉住顺序）。
- 只 GET（HEAD/POST → 405）；`..`、绝对路径、反斜杠、编码 `%2e%2e` → 400；前缀外/目录/
  不存在 → 404；**符号链接/目录联接逃逸 → 403**（Windows 用 `mklink /J` 实测）。
- 内容类型按扩展名；`manifest.json` 带 `Cache-Control: no-store`。
- 目录不存在时入口照常启动（`event=muxd_upgrade_dir_missing`），`/upgrade/*` 返回 404。
- 单元 `server/ingress/nycdesk-muxd.service` 已加该参数；`docs/ingress.md` §3.2 加建目录命令。

### C. Android 安装拉起

- `core/UpdateFlow.kt`：钉表为空 → 拒绝且不下载 → 清单 → 版本/平台/渠道 → 下载 →
  `PackageManager.getPackageArchiveInfo` 读签名证书 SHA-256 → 指纹/size/sha256 →
  `UpdateInstaller` 交给 `PackageInstaller`。依赖全部注入，JVM 单测跑完整链路。
- `AndroidUpdateDeps.kt` + `UpdateInstallReceiver.kt`：`STATUS_PENDING_USER_ACTION` 必须
  `startActivity` 打开系统安装界面（不做就"点了没反应"）；**不调用**
  `setRequiresUserAction(false)`；`REQUEST_INSTALL_PACKAGES` 已加；`versionCode` 仍需递增。
- `core/UpdateTexts.kt`：每个原因码一句不同文案；`installPrompt` 明确写"需要你点一下「安装」"；
  空钉表 → "更新通道未启用"。
- MainActivity 加「版本更新」区块（地址 + 检查更新 + 结论）。
- 发布证书工具：`manifesttool release-cert --cert release.pem` 打印
  `release_cert_sha256=`（与 `apksigner verify --print-certs` 同算法）；
  `manifesttool gen-key --pub-out pub.pem` 一步出公钥 PEM。

## 验证（本分支树，2026-12-07）

| 项 | 结果 |
|---|---|
| `go vet ./...` + `go test ./... -race -count=1`（signaling） | 全 ok（新增 `upgradeapply`） |
| ingress `go vet` + `go test` | 全 ok（新增 7 条 muxd 用例，符号链接逃逸在 Windows 用目录联接实测） |
| `apps/android_server` `:app:testDebugUnitTest --rerun-tasks --offline` | **123 / 0 / 0**（第二批 +14） |
| `apps/android` | **982 / 0 / 3**（main 前进后的基线，未下降） |
| 门禁 / selftest / gen.py | **10/10 PASS**；selftest **44/44**；`gen.py --check` 12 files（dup **19124/19752，headroom 628**，收尾只刷一次基线） |
| 端到端（本机 Windows，真进程） | `--version` → `nycdesk-upgrade 0.4.0`；`--check` 对 0.5.0 清单 → **exit 10**，输出三行 `current_version/manifest_version/upgrade_available`；造半升级 journal → **exit 6 + PENDING**；终态 journal 不挡检查；`build-upgrade-bundle.sh` 出包并逐平台 `upgrade-verify OK` |

### 红→绿原文（第二批）

```
### A1 不检查 .. 穿越
--- FAIL: TestUpgradeRejectsTraversalAndMethods  (plain traversal 期望 400，实际 404)
### A2 manifest 不带 no-store
--- FAIL: TestUpgradeServesManifestUncached  (清单必须 no-store)
### B1 回滚什么都不做
--- FAIL: TestApplyRollsBackWhenRestartFails  (signaling-linux-amd64 没有回滚："new-signaling")
### B2 下载后不比摘要
--- FAIL: TestApplyRefusesBadChecksumBeforeTouchingAnything  (必须报 bad_sha256：<nil>)
### B3 看不见半升级态
--- FAIL: TestMainRefusesPendingUpgrade  (有半升级态必须返回 6，实际 3)
### C1 钉表为空也继续
UpdateFlowTest > 钉表为空时通道关闭且不下载任何东西 FAILED   (12 tests, 1 failed)
### 复原后
ok upgradeapply / upgradecmd / muxd；android_server 123/0/0
```

五类失败路径（校验、rename、重启、健康检查、回滚后再失败）在 `apply_test.go` 里各一条，
用真实临时目录 + 可注入的 rename/systemctl/健康探针；"回滚后仍不健康"与"回滚 rename 失败"
分别断言 `ErrRollbackFailed` 与 journal `rollback_failed`。

## 未验证 / 未交付（如实）

1. **真 systemd 上的 `--apply` 没有在本机跑过**（Windows 无 systemctl）：CLI 只验证到下载前的
   判定与 pending/journal 分支；事务本身由临时目录单测覆盖。上线第一次 `--apply` 请按
   runbook §4.1 的顺序，先 `--check`（0/10）再 `--apply`，并保留 `journalctl -u nycdesk-signaling`。
2. **无人值守 systemd timer 未交付**（设计见文档 §2.5；启用它等于授权自动重启）。
3. **Android 真机安装没有验证**（`DEFERRED`，约定不碰任何手机）：三步验法是——① 点「检查更新」
   看到"发现新版本"；② 系统安装界面出现且需要点「安装」；③ 安装后 `versionName` 变化、服务器
   组件随之更新。钉表为空时第一步就会显示"更新通道未启用"，这是预期。
4. 发布证书指纹仍未配置（需要 release keystore）。

## 上线必须人工做的步骤（照做）

1. **打包机**：`VERSION` 改成新版本 → `bash tools/deploy/aws-ubuntu22/build-deploy.sh`（两架构）。
2. **打包机**：`bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh --version <ver> --base-url https://<入口地址>/upgrade --min-from <线上版本> --key <私钥> --key-id nycd-upgrade-2026a`，
   确认最后每平台一行 `OK … upgrade=true`。
3. **服务器**：`sudo install -d -m 0750 -o root -g nycdesk /var/lib/nycdesk/upgrade`；
   把 `manifest.json` 与 `*.tar.gz` 放进去（0644）。
4. **服务器**：`muxd` 单元确认有 `-upgrade-dir /var/lib/nycdesk/upgrade`；没有就按新单元重启一次入口
   （这一步会断在线会话，选低峰）。
5. **服务器**：外部 `curl https://<入口地址>/upgrade/manifest.json` 应拿到 JSON 且
   `cache-control: no-store`；`curl .../upgrade/<artifact>.tar.gz -o /tmp/x` 的 sha256 与清单一致。
6. **服务器**：`nycdesk-upgrade --check …` → 0 或 10；再 `--apply`。
7. **失败处置**：退出码 4 → 看日志，可重试一次；5 → 人工（文件已在 `upgrade/rollback/<ver>/`）；
   6 → `--recover`。
8. **手机**：要开更新通道，先把 release 证书 SHA-256 填进 `ApkUpdatePolicy.pinnedSignerSha256`
   并出一个带 `versionCode+1` 的 APK —— 在填之前手机端只会显示"更新通道未启用"。

## 第二批补：发布证书钉表与 release 签名（2026-12-07 用户批准后）

- 钉表填入正式发布证书（`nycdesk-release.jks`，别名 `nycdesk`）的 SHA-256：
  `eaec04c88865e10272ad6a66dc06d18654d69f67a3a8dcabbd4f1f2da7d29ca6`。
- **一次真实的转录错误**：从 `keytool` 的 `EA:EC:04:C8:…` 抄成常量时写成了 `eaecc404…`。
  用 `apksigner verify --print-certs` 对真实 release APK 复核时发现（正确值 `eaec04c8…`）。
  这也是"两套独立工具互相对照"的价值——手抄 64 位 hex 出错率不低，而错一个字符的表现是
  "用户永远装不上合法更新"。现在代码里的常量与签名后的 APK 逐字符相等（见验证）。
- release 签名从 `NYCDESK_KEYSTORE_PROPERTIES` 指向的 properties 读
  （`storeFile/storePassword/keyAlias/keyPassword`）；**未设置 → release 未签名 + 警告，
  不退回 debug 签名**（实测：`app-release-unsigned.apk` + 警告行）。
- `versionCode` 由 `buildSrc/NycdVersion.kt` 从 `VERSION` 推导（`major*10000+minor*100+patch`），
  实测 debug/release 都是 `versionCode 400 / versionName 0.4.0`。
- 共享给 NYCD-163 的位置：`apps/android_server/buildSrc/src/main/kotlin/NycdVersion.kt`
  （`NycdVersion.text(File)` / `NycdVersion.code(String)`）。
- 用例：钉表等于发布证书；用钉表验正式证书签的包放行；**内容哈希一致但换一把密钥签名**仍
  拒绝；注入空钉表仍拒绝（fail-closed 与"当前有值"无关）。
