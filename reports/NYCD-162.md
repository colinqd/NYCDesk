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


# 第三批（2026-12-07）：Captain 实装复核发现的三个缺陷

三个缺陷都是「代码在我这儿是绿的、上机就是错的」，所以这一批的重点不是加功能，
而是把每一处验收口径都用可执行的证据钉住（含每条新断言的「怎么让它红过」）。

## 缺陷 1（阻断）：清单被入口以明文托管 —— 托管挪到 signaling，muxd 那条路径删除

**根因**：第一版把 `/upgrade/` 静态托管放进 `muxd`。`muxd` 只搬字节、**不终止 TLS**，
它上面能提供的只有明文 HTTP。于是 `https://<入口>/upgrade/manifest.json` 拿到的是入口转发过去的
明文响应，`http://` 打过去同样是 200 —— "清单必须 https"这条契约在传输层已经不成立，
而签名清单的全部意义都建立在"你拿到的是发布方在 https 上给的那份"。

**改法**（托管搬到终止 TLS 的那个进程）：

- 新增 `server/signaling/internal/app/upgradehttp.go`（197 行）：`isUpgradeHTTPPrefix` /
  `replayConn` / `upgradeHandler` / `serveUpgradeConn` / `newUpgradeHandler` / `contentTypeFor`。
- `internal/app/server.go`：`Config.UpgradeDir`（:69）；per-connection goroutine 在 TLS 握手之后
  `bufio.Peek(5)`，`GET `/`HEAD ` 走 HTTP，其余用 `replayConn` 原样交回 ndjson（:306-320）。
  **只对 `-transport ndjson` 生效**：WS transport 的握手本身就是 `GET /… Upgrade: websocket`。
- `internal/app/launch.go`：`-upgrade-dir`。
- 单元模板 `systemd/nycdesk-signaling.service.in`：ExecStart 加 `-upgrade-dir /var/lib/nycdesk/upgrade`；
  `install-signaling.sh` 建目录 `0750 root:nycdesk`（**不清理已有内容** —— 清一次等于让所有检查拿到旧清单）；
  `predeploy-check.sh` 加一条断言。
- **删除** `server/ingress/internal/muxd/upgrade.go` 与 `upgrade_test.go`；`muxd` 的 `UpgradeDir` /
  `-upgrade-dir` / 单元里的该参数一并删掉；`docs/ingress.md` 改为"托管不在入口"。

**行为**（`upgradehttp.go`）：只 GET/HEAD（其它 405 + `Allow`）；`..`、绝对化的相对路径、`\` → 400；
符号链接/目录联接逃逸 → 403；目录/不存在 → 404；`manifest.json` 带 `Cache-Control: no-store`；
目录不存在时信令照常起，只打一行 `event=upgrade_dir_unavailable`。

**验收（Captain 复核口径）**：

```bash
curl -sk -D- https://<入口>/upgrade/manifest.json | head -3   # 200 + cache-control: no-store
curl -sk -o /dev/null -w '%{http_code}\n' https://<入口>/upgrade/nope.json        # 404
curl -sk -o /dev/null -w '%{http_code}\n' https://<入口>/upgrade/leak/secret.json # 403（目录里放了逃逸链接）
curl -s  -o /dev/null -w '%{http_code}\n' http://<入口>/upgrade/manifest.json     # 不再是 200
```

### 红→绿（缺陷 1）

- `TestRunServesUpgradeOverListener` 第一次是**红的**：`读响应失败：unexpected EOF`。
  原因：`http.Server.Serve` 把连接交给自己的 goroutine 后立刻返回，调用方紧接着 `Close`，
  响应还没写完 —— 是真 bug，不是测试写错。改法：`ConnState` 在 `Closed/Hijacked` 时放行
  `singleConnListener.Accept`，`Serve` 等到这条连接真的结束。→ 绿。
- 一次变异同时打红 5 条（去掉 `no-store`、放行 `..`、放行所有方法、取消符号链接检查、
  `isUpgradeHTTPPrefix` 恒 true）。原文：

```
--- FAIL: TestUpgradeHandlerServesManifestUncached        upgradehttp_internal_test.go:57: 清单必须 no-store，实际 "max-age=60"
--- FAIL: TestUpgradeHandlerRejectsTraversalAndMethods    upgradehttp_internal_test.go:107: GET /upgrade/../manifest.json：期望 400，实际 404
--- FAIL: TestUpgradeHandlerRejectsSymlinkEscape          upgradehttp_internal_test.go:132: 链接逃逸必须 403，实际 200
--- FAIL: TestRunServesUpgradeOverListener                upgradehttp_internal_test.go:187: 清单必须 no-store："max-age=60"
--- FAIL: TestUpgradePrefixSniffIsNarrow                  upgradehttp_internal_test.go:198: "{\"id\"" 不该被当成升级 HTTP 请求
```

复原后：`ok nycdesk/signaling/internal/app 2.743s`。
`predeploy-check.sh` 新断言的正反向：模板里有 `-upgrade-dir /var/lib/nycdesk/upgrade` → `FOUND`；
把它从模板里删掉 → `NOT_FOUND`（同一条 `grep -qE` 判据）。

## 缺陷 2（阻断）：`--check` 用系统根、不认私有 PKI

**根因**：更新机用的是自签私有 CA，`--check` 用系统根，线上每次检查都是
`x509: certificate signed by unknown authority` + 退出码 **1**。退出码 1 是"可重试"档，
脚本据此判定网络故障并退避重试 —— 永远重试不到成功，还把"配置缺信任锚"这个真因掩盖了。

**改法**（`internal/upgradecmd/main.go`）：

- 新 flag `--ca`，默认 `/opt/nycdesk/signaling/tls/ca.pem`（部署包里那张 CA）。
- `newTLSClient`（:501）：读 PEM 建 `x509.NewCertPool` 并设 `tls.Config.RootCAs` ——
  **设了 RootCAs 就只用这个池**（不回落系统根；能回落等于任何公网 CA 都能冒充更新机）。
- 不可用 → `ca_bundle_unusable`，退出码 **3**（配置错，重试无用）。
- 清单取回与 `--apply` 的产物下载**共用**同一个客户端：不存在"清单钉了、产物没钉"的缝。
- 只有"这次真会发 https 请求"时才把 `--ca` 当必需：离线看本机路径清单不建 TLS 连接，不被挡。

**Android 半边（`apps/android_server`）**：清单里带 APK 的 sha256 与发布签名指纹，但清单本身走 TLS ——
TLS 被中间人替换时，"自己签的清单 + 自己的 APK"会通过后面两道校验。所以下载路径也钉：

- 新增 `core/UpdateTlsPin.kt`：钉**签发 CA** 的 SPKI SHA-256（与客户端 `TlsPin`、
  Go 侧 `secure.FingerprintSPKI` 同一口径），**用 pin 取代链校验**；链上必须有签发 CA（≥2 张），
  只有叶子报 `tls_chain_incomplete`、**不退回**比叶子；空钉表 = 通道关闭（`tls_update_pin_missing`）。
- 钉表放 `app/src/main/assets/update-pins.txt`（值 `b4dda2d5…`，与 `pki/manifest.json` 的 `pins` 相同）：
  pin 是部署事实，不写进 Kotlin 源码（写进去要撞 `trustpin` 门禁，也会让"改字符串发版"变成常规操作）。
- `AndroidUpdateDeps`：`SSLContext` + pin 锚定 `X509TrustManager`，主机名不参与判定
  （pin 已把身份绑到公钥）；JSSE 会把信任失败包进 `SSLHandshakeException`，所以顺着 cause
  把 `UpdateTlsPinException` **原样抛出**。
- `UpdateFlow`：`UpdateTlsPinException` → `Rejected(reason)` 而不是 `Failed(MANIFEST_UNREACHABLE)`，
  界面文案"已拒绝（可能有人在中间）"。

### 红→绿（缺陷 2）

- 变异：`newTLSClient` 里加 `InsecureSkipVerify: true`（模拟"信任锚没生效"）：

```
--- FAIL: TestTLSClientRejectsUnknownCA   ca_test.go:107: 错 CA 必须被拒：能连上说明信任锚没生效（系统根或 InsecureSkipVerify 在放行）
--- FAIL: TestCheckFetchesManifestOverPrivatePKI   ca_test.go:183: 错 CA 应当被归为 manifest_unreachable，实际 <nil>
```

复原后 `ok nycdesk/signaling/internal/upgradecmd 2.216s`。
- Kotlin 变异（去掉 `UpdateFlow` 的 pin 分支 + 让 `require` 不比对 pin），3 条红：

```
RED: 更新服务器身份不对时如实拒绝而不是报网络故障 | ClassCastException: UpdateOutcome$Failed cannot be cast to UpdateOutcome$Rejected
RED: CA 不在钉表里时拒绝 | AssertionError: 应当拒绝，实际通过了
RED: 钉叶子不认 CA 的口径下拒绝 | AssertionError: 应当拒绝，实际通过了
22 tests completed, 3 failed
```

复原后 `BUILD SUCCESSFUL`（整包 132 用例 0 失败）。

## 缺陷 3：`build-upgrade-bundle.sh` 在 Windows 上必挂

**根因**：脚本把 MSYS 路径（`/d/...`、`/tmp/...`）直接交给**原生**程序 `openssl` 与 `go run`，
它们不认识 MSYS 路径；同时 `2>/dev/null` 把错误吞掉，于是"文件不存在"表现成一句看不懂的失败。
`--arch` 默认要两个架构，而 Windows 打包机上通常只有本机架构的产物 → 直接 `die`。

**改法**（`tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh`）：

- `native_exe_path()`（`cygpath -w`）用于所有交给 openssl / go 的路径：`-in`、`-out`、`--key`、
  `--in`、`--out`、`--pub`；`tar` 仍用 `cygpath -m` + `--force-local`。
- 去掉静默重定向：`openssl pkey` 失败时报出实际路径并说明"openssl 是原生程序"；
  `stat` 改成"先探测一次 `-c` 是否可用，再取值"，不再 `2>/dev/null || stat -f`。
- `--arch`：默认**只登记已有产物的架构**（三个二进制齐才算完整），并在开头打印选了哪些；
  显式 `--arch arm64`/`both` 而缺产物时给一条明确提示；非法值（`mips`）报 `只接受 amd64|arm64|both`。
- 结尾"下一步"改成：放进**信令**机的 `/var/lib/nycdesk/upgrade/`，由信令以 https 托管。

**实测（Git Bash / Windows，本分支树）**：

```
$ bash tools/deploy/aws-ubuntu22/build-upgrade-bundle.sh --package "$T/pkg" --out "$T/out" \
      --version 0.5.0 --base-url https://signal.example.com/upgrade --min-from 0.4.0 \
      --key "$T/key8.pem" --key-id nycd-upgrade-test
  arch=amd64（自动：/tmp/tmp.ZFlqdyOO5D/pkg/bin 里三个二进制齐的架构）
  nycdesk-server-0.5.0-linux-amd64.tar.gz
  signed key_id=nycd-upgrade-test fingerprint=bd6bcf549ee14831 version=0.5.0
  OK version=0.5.0 platform=linux-amd64 upgrade=true sha256=8390d12a5cb2ee60b53f09e3d9ca1a5f5ebee940af04ff9a252d81c7dc7fa863 size=463
  == 产物 == ./manifest.json ./manifest.unsigned.json ./nycdesk-server-0.5.0-linux-amd64.tar.gz ./upgrade-pub.pem
```

（`$T` 是临时目录，密钥是**临时生成的 P-256 测试密钥**，与发布私钥无关，测完即删。）

修之前同一台机器上的真实失败（逐字）：

```
ecparam: Can't open "/tmp/tmp.rBGPrlwLy3/key.pem" for writing, No such file or directory
manifesttool: 读 /tmp/tmp.ZFlqdyOO5D/key.pem 失败：open /tmp/tmp.ZFlqdyOO5D/key.pem: The system cannot find the path specified.
```

三条 `--arch` 反例（exit 都是 2）：

```
--arch arm64 缺产物：/tmp/…/pkg/bin 里没有 signaling-linux-arm64 muxd-linux-arm64 nycdesk-relay-linux-arm64；已有的完整架构：amd64
--arch 只接受 amd64|arm64|both，收到 "mips"
```

## 验证数字（第三批，本分支树 2026-12-07）

| 项 | 命令 | 结果 |
|---|---|---|
| signaling 全量 | `cd server/signaling && go vet ./... && go test ./... -count=1` | 18 个包全 ok（含 `test/e2e` 8.2s、`test/qa` 37.2s） |
| signaling 关键包 race | `go test ./internal/app/ ./internal/upgradecmd/ ./internal/upgradeapply/ -race` | 三个包全 ok |
| ingress | `cd server/ingress && go vet ./... && go build ./... && go test ./... -race` | `internal/muxd` ok 4.46s |
| android_server | `cd apps/android_server && ./gradlew :app:testDebugUnitTest --rerun-tasks` | **132 用例 0 失败**（第二批 123，本批 +9：UpdateTlsPin 8 + UpdateFlow 1） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| selftest | `python tools/ci/runall.py --selftest` | 44/44 |
| 协议 | `python protocol/codegen/gen.py --check` | 12 files up to date（schema_rev=25） |
| dup | `python tools/ci/dupcheck.py` | 19462/1320472（1.47%），cap 19807，headroom **345**，input `d5a891afbec3` |

dup 基线按门禁提示刷新了一次（`--update-baseline`），并按规则重签了 `rules.lock.json`
（`--update-lock --why "…阈值未改"`），两个文件都已转成 LF；阈值一个没动。
headroom 从第二批的 628 降到 345（本批新增的测试与 handler 里有一段结构相近），仍 PASS，但已接近 200 黄线：
下一批开工前应先抽一次公共段（`singleConnListener`/`replayConn` 的测试脚手架与新用例的 fixture 是候选）。

## 仍需人工 / 未验证（如实）

- **真 systemd 上的 `/upgrade/` 与 `--apply`**：本机是 Windows，无 `systemctl`。托管路径已由
  `TestRunServesUpgradeOverListener` 在**真监听器**上验证（TLS 握手层以上；该用例跑的是无 TLS 的
  `Run`，握手层由生产单元提供）。四条 `curl` 验收由 Captain 重装后执行。
- **Android 真机**：不碰任何手机（用户口径）。`UpdateTlsPin` 只在 JVM 单测里用 devcert 夹具验证，
  真机与真服务器的 TLS 握手未验 → DEFERRED。出包后用户自装的三步验法：
  ①填 `https://<入口>/upgrade` 点"检查更新"，应出现版本号而不是"连不上"；
  ②把 assets 里的 pin 改成错值重发一版，应报"已拒绝（可能有人在中间）"；
  ③正常路径上系统弹安装界面并成功装上新版本。
- **Android 钉的是哪张 CA**：按 Captain 原话钉 `b4dda2d5…`（= `pki/manifest.json` 的 `pins`，即信令 CA）。
  更新清单与产物现在由信令进程托管，用的正是这张 CA 的叶子，口径自洽；若将来更新机换成另一张 CA，
  **必须同时改 `assets/update-pins.txt` 与 `pki/manifest.json` 并重发包**（单测里有一条钉住两边一致）。
- `predeploy-check.sh` 的新断言只做了 grep 正反向验证，未在完整部署包上跑（本机缺 `dist/signaling-deploy`）。

## 上线必须人工做的步骤（第三批，照做）

1. **重装 signaling**：新单元带 `-upgrade-dir /var/lib/nycdesk/upgrade`，`install-signaling.sh` 会建目录；
   `systemctl daemon-reload && systemctl restart nycdesk-signaling`。日志里应有
   `upgrade_dir=/var/lib/nycdesk/upgrade path=/upgrade/`。
2. **重装 muxd**：新单元**没有** `-upgrade-dir`；`systemctl daemon-reload && systemctl restart nycdesk-muxd`。
3. 按上面四条 `curl` 复核：https 200 + `no-store`、https 404、https 403、**明文 http 不再是 200**。
4. `nycdesk-upgrade --check … --ca /opt/nycdesk/signaling/tls/ca.pem` → 0 或 10；
   把 `--ca` 指到一个错文件应得 **3**（`ca_bundle_unusable`）。
5. Android 侧：新 APK 已内置 `update-pins.txt`（`b4dda2d5…`），用户自装后按上面三步验。

# 第四批（2026-12-07，收口）：装完校验**生效** ExecStart —— drop-in 会把模板里的参数整条顶掉

Captain 在 AWS 上装完复核时踩到：`/etc/systemd/system/nycdesk-signaling.service.d/` 下的
`override.conf` / `relay.conf` 用「`ExecStart=` 空值 + 整行重写」覆盖启动参数 —— systemd 的语义是
**最后一次赋值生效**，空值那行把模板里的整条 ExecStart 清掉。于是模板里有 `-upgrade-dir`、
线上进程没有：安装"成功"、重启"成功"、日志里没有 `upgrade_dir=`、`/upgrade/` 404，
而仓库里每个 grep 都显示参数在。**检查的对象（模板）与被检查的对象（生效配置）不是同一个。**

## 改法

- 新增 `tools/deploy/aws-ubuntu22/unit-effective.sh`（install 与 predeploy 共用）：
  - `unit_args_state <service> <arg>…` → 0 无法评估 / 1 全部命中 / 2 有缺失（缺失项打到 stdout）；
  - `unit_missing_remedy` → 打印处置并列出站点自己的 drop-in 路径；
  - `require_unit_args` → 命中或无法评估返回 0（无法评估打 WARN），缺失返回 1。
  判据只来自 `systemctl show -p ExecStart --value`，**不 grep 模板**。
- `install-signaling.sh`：`systemctl daemon-reload` 之后、**重启之前**校验；缺 `-upgrade-dir`
  → 打印处置 + 非零退出（此时旧进程仍按旧参数在跑，不会留下"看起来装好了"的状态）；
  启用中继时同时校验 `-relay-addr` / `-relay-port`；部署包缺这个文件时 WARN 而不是静默通过。
- `predeploy-check.sh`：新增 5b 段做同一条断言；`unit-effective.sh` 进必检文件清单；
  打包机没有 systemd 时报 **SKIP**（不是 PASS）。
- `build-deploy.sh`：把 `unit-effective.sh` 打进部署包。
- `docs/signaling-deploy-runbook.md` §4.1：新增「部署形态的坑」四条规则（先 `systemctl show`、
  装完会自动中止、升级参数同步进 drop-in、中继同理）。
- `docs/known-flakes.md`：Captain 要求顺手记 flake，仓库此前没有集中列表，新建：
  `local_input`（已确认，`reports/NYCD-132.md:216`）；`host_audio_stop_keeps_video_flowing`
  标 **待复现**（Captain 转述曾偶发红，本线程未复现；写清复现方法与"待复现不能用来解释一次红"）。

## 红→绿（假 systemctl 的 ExecStart 夹具）

```
# 有 -upgrade-dir
生效配置确认：nycdesk-signaling 的 ExecStart 含 -upgrade-dir /var/lib/nycdesk/upgrade
rc=0
# drop-in 覆盖掉（ExecStart 里没有该参数）
rc=1
FAIL: 生效的 ExecStart 里没有：-upgrade-dir /var/lib/nycdesk/upgrade
      后果：该功能不会生效（… 症状是 200 变 404）。
      最可能的原因：/etc/systemd/system/nycdesk-signaling.service.d/ 下有 drop-in 用「ExecStart=（空值）+ 整行重写」覆盖了启动参数。
      处置：把缺的参数加进那条 drop-in 的 ExecStart 行（不要只改模板），然后
            systemctl daemon-reload && systemctl restart nycdesk-signaling
```

（第二组的 `require_unit_args … || exit 1` 之后没有打印 `NOT_REACHED` —— 中止真的发生了。）
`predeploy-check.sh` 的 5b 段用同一组夹具：有参数 → `PASS 生效 ExecStart 含 -upgrade-dir`；
去掉参数 → `FAIL 生效 ExecStart 缺：-upgrade-dir …`；无 systemctl → `SKIP 本机不是目标服务器`。

## 验证（第四批，本分支树，已 rebase 到 main `aacd061e`）

| 项 | 结果 |
|---|---|
| 门禁 `runall.py` | **10/10 PASS** |
| selftest | 44/44 |
| `gen.py --check` | 12 files（schema_rev=25） |
| dup | **19944/1330861（1.50%），cap 19963，headroom 19 → YELLOW** |
| 脚本语法 | 四个改动的脚本 `bash -n` 全过 |

**dup 余量只剩 19（YELLOW）——如实说明归属**：这一批只加了 `.sh` 与 `.md`，而 dup 不统计这两类；
tokens 从 19462 涨到 19944 是 main 上前几个合并（161/164 等，`apps/android/app` 平台代码 10243→10574）
造成的。本批自身只有一条 70 token 的重复块（`upgradehttp_internal_test.go:158` ↔ `w16_test.go:220`
的"起服务等 ready"样板，分属 `package app` 与 `package app_test`，跨包无法共用私有夹具）。
基线已按门禁提示刷新（`--update-baseline`）并重签 `rules.lock.json`，**阈值一个没动**。
**下一批开工前必须先抽公共段**（规则：不许抬 cap）。

## 未做 / 下一批

- `nycdesk-upgrade --dry-run`（Captain 说跑真 `--apply` 之前可能先用它验）：本批未做。做法已经清楚——
  在 `Main` 里 `--apply` + `--dry-run` 时走 `Checker.Run` 拿到 plan，打印「将替换的文件 → 目标路径 /
  将重启的单元」后返回 0，**不下载、不落 journal、不重启**；测试用假 Prober/Runner 断言"没有一次
  Runner 调用"。留到下一批做，避免收口这一轮再动事务代码。
- 真 systemd 上的 `--apply`：仍待 Captain 低峰期实跑。

# 第五批（2026-12-07，收口）：`--apply --dry-run` 预演

用途：Captain 在低峰期跑真 `--apply` 之前，先看"会发生什么"。前提是它**真的什么都不做** ——
一个会偷偷下载/建目录/写 journal 的"预演"等于一次没人盯着的真升级。

## 实现

- `internal/upgradecmd/main.go`：新 flag `--dry-run`；**必须与 `--apply` 一起用**，
  否则 `exit 2`（单独用会被误当成一次 `--check`；"我以为只是看一眼，结果装了"是这套工具最坏的失败模式）。
- 预演在 `Checker.Run` 拿到判定之后、`upgradeapply.Apply` 之前返回：只读地打印
  「本机组件版本 / 清单版本 / 候选替换（源→目标）/ 将重启的单元」，退出码与 `--check` 同义
  （0 已最新、10 有可升级）；半升级态仍是 6（`Inspect` 只读，预演也先被 journal 拦住）。
- `internal/upgradecmd/report.go`：`applyPreview` / `previewApply` 只由 `Options` 的**静态字段**
  （Files / Unit）算出，绝不调用 `Download` / `Runner` / `Health`；`report()` 多一个可选预演参数，
  `--json` 时同一行 JSON 带 `"dry_run":true`、`"would_replace":[{name,target,unit}]`、`"would_restart":[…]`，
  非预演时 JSON 与第三批逐字段相同（有用例钉住）。
- 文档：`docs/signaling-upgrade.md` §2.4 新增「预演」小节（含 JSON 字段与退出码），
  runbook §4.1 在"先 `--check`"与"人执行升级"之间插入 `--apply --dry-run` 一步。

## 红→绿（五条关键断言各自被造红）

1. **四类副作用调用零次**（变异：让 `previewApply` 偷偷下载一次）：
   `dryrun_test.go:67: 预演不许下载产物，实际调用了 1 次 Download`；
   再分别变异 Runner / Health：
   `dryrun_test.go:70: 预演不许执行 systemctl（重启/reload），实际 1 次`、
   `dryrun_test.go:73: 预演不许做健康检查，实际 1 次`。
   同一用例还断言 `<install-dir>/upgrade` **目录没有被创建**（journal 会落在那里）。
2. **缺 `--apply` 报用法错**（变异：把这条守卫关掉）：
   `TestMainRefusesDryRunWithoutApply` 期望 2，实际拿到 **3**（它悄悄走成了一次 --check，撞到公钥缺失）。
3. **文本预演报告**（变异：`would_restart` 打成 `WRONG`）：
   `dryrun_test.go:162: 预演输出缺 "would_restart=nycdesk-signaling,nycdesk-muxd,nycdesk-relay"`。
4. **JSON 预演字段**（同一变异：`"dry_run"` 打成 `false`）：
   `dryrun_test.go:192: JSON 必须标明 dry_run 且 upgrade_available`。
5. **非预演的 `--json` 不变**：`TestReportCheckJSONUnchangedWithoutPreview`（预演字段不许泄漏到 `--check`）。

复原后：`ok nycdesk/signaling/internal/upgradecmd 1.765s`。

## 顺手：已知 flake 补 NYCD-164 的观察

`docs/known-flakes.md` 第 1 条（`host_audio_stop_keeps_video_flowing`）从「待复现」改成
**已观察到**，把 NYCD-164 §5.1 的两处记录写进"状态/证据"：最终两轮全绿（`85/85`），
其中一轮红过一次（`audio_after <= 1` 拿到 2 个在路上的包）；并注明**不是本次改动引起**、
**没有放宽任何断言**。

## 验证（第五批，本分支树）

| 项 | 结果 |
|---|---|
| signaling 全量 `go test ./...` | 18 包全 ok |
| `internal/upgradecmd` / `internal/app` / `internal/upgradeapply` `-race` | 三个包全 ok |
| 门禁 `runall.py` | **10/10 PASS** |
| selftest | 44/44 |
| `gen.py --check` | 12 files（schema_rev=25） |
| dup | **19944/1332657，cap 19990，headroom 46（YELLOW）** |

**dup 的口径**：本批新增约 1.8k token 的 Go（`report.go` + `dryrun_test.go`），但 **dup tokens 与上一批
完全相同（19944）** —— 因为顺手把 `dryrun_test` 里那段与 `main_test.go:92` 重复的
「checker + signManifest + Run」抽成了 `upgradeResult`（消掉一个 58-token 块）。
cap 随总 token 从 19963 涨到 19990，headroom 反而从 19 回到 **46**；阈值一个没动，
基线按门禁要求刷新（`--update-baseline` + 重签 lock，see why）。仍是 YELLOW：下一批先抽公共段再写新测试。

## 下一批 / 留给 Captain

- 真 systemd 上的 `--apply`（先用 `--apply --dry-run` 看预演，再真跑）。预期输出：

```bash
sudo /opt/nycdesk/signaling/bin/nycdesk-upgrade --apply --dry-run \
  --manifest https://<入口>/upgrade/manifest.json --pub /opt/nycdesk/signaling/pki/upgrade-pub.pem \
  --key-id nycd-upgrade-2026a --ca /opt/nycdesk/signaling/tls/ca.pem ; echo "exit=$?"
# current_version=0.4.0 / manifest_version=… / upgrade_available=yes|no
# dry_run=yes + would_replace=… -> …（单元 …）+ would_restart=…
# exit=10（有新版）或 0（已最新）
```

# 第六批（2026-12-07，归档前最后一步）：切出 0.4.1，供生产首次真 `--apply`

改动只有一个语义变更：仓库根 `VERSION` `0.4.0 → 0.4.1`（当前 main 内容原样，作为自升级的第一个
真实受验版本）。其余是本节的报告与两处文档（§2.6 发布五步、runbook 的"发布目录不随重装清除"）。

## 产物（绝对路径，本机）

> 重建说明：第一次出包时 `VERSION` 的改动**还没提交**，包内 `commit=` 是 `735abcb7`（旧 head）。
> 为了满足"包内 `commit=<新 head>`"，提交后又用同一份源码重建了一次，下面**全部是新值**，旧值作废。

`C:/Users/DHL/.capy/work/nycd162-0.4.1/upgrade/`

| 文件 | sha256 | 用途 |
|---|---|---|
| `manifest.unsigned.json` | `5cf0e4a57db9c193b0c08d70358453885a49228c846d6a58c5ba405af03f2048` | **Captain 用发布私钥签名**的输入 |
| `nycdesk-server-0.4.1-linux-amd64.tar.gz` | `4390e9503b8b28f4460c198961c5676594c5662871feba0f5616cdf37712c1ae` | amd64 产物（6 513 992 字节） |
| `nycdesk-server-0.4.1-linux-arm64.tar.gz` | `ae357d878adc4da7ce4ba22eb148228257a798ac0ac962e1c3de035712872222` | arm64 产物（5 867 631 字节） |
| `manifest.json` | `6b3465bd5bd098af9c87220598a2ed96589b00f4b9ecc1d6226684844de3efbb` | ⚠️ **用本线程临时测试密钥签的，只用于验证通路，绝不能发布** |
| `upgrade-pub.pem` | `652760c0da553326e39c6e51596acddb7c77366a01c65a1ef5a2a149719882d1` | 上面那把临时密钥的公钥（同一条说明） |

部署包（`dist/signaling-deploy/`，`.gitignore` 覆盖）关键行：

```
commit=10365817
app_version=0.4.1
arch=amd64 arm64
```

**未签名清单内容**（逐字）：

```json
{"schema":1,"channel":"prod","version":"0.4.1","released_at":"2026-12-07T03:55:31Z","min_from_version":"0.4.0","signing_key_id":"nycd-upgrade-thread-test","artifacts":[{"platform":"linux-amd64","url":"https://100.27.204.28:8443/upgrade/nycdesk-server-0.4.1-linux-amd64.tar.gz","sha256":"4390e950…","size":6513992},{"platform":"linux-arm64","url":"https://100.27.204.28:8443/upgrade/nycdesk-server-0.4.1-linux-arm64.tar.gz","sha256":"ae357d87…","size":5867631}]}
```

注意 `signing_key_id` 是临时值 `nycd-upgrade-thread-test`：**Captain 重签时必须换成发布 key_id**
（例如 `nycd-upgrade-2026a`），签完 `upgrade-verify` 复核一次。

## 证据

1. **二进制 `--version`（amd64，WSL 里真执行）**：

```
signaling-linux-amd64        signaling-linux 0.4.1
muxd-linux-amd64             muxd 0.4.1
nycdesk-relay-linux-amd64    relay 0.4.1
nycdesk-upgrade-linux-amd64  nycdesk-upgrade 0.4.1
```

arm64 的四个二进制在 amd64 主机上**跑不了**（`Exec format error`，exit 126），只做了内嵌字符串核对
（每个文件里 `0.4.1` 命中 1 次）+ 同一构建脚本、同一 `VERSION` 注入；要真执行需要 arm64 机器。

2. **tarball 结构**：`bin/`（三个二进制）+ `SHA256SUMS` + `VERSION`，`VERSION` 内是 `app_version=0.4.1`；
   脚本自己用包内 `SHA256SUMS` 复核过成员。

3. **`--min-from 0.4.0` 的判定**（`manifesttool upgrade-verify`，每个平台各一次；临时密钥）：

```
installed=0.4.0 -> OK version=0.4.1 platform=linux-amd64 upgrade=true  sha256=4390e950… size=6513992
installed=0.4.1 -> OK version=0.4.1 platform=linux-amd64 upgrade=false sha256=4390e950… size=6513992
（打包脚本对 linux-arm64 同样打印 `upgrade=true`，见上一节的原始输出）
```

即 0.4.0 → 0.4.1 判「可升级」，同版本重跑判「已最新」（幂等，不会反复重启服务）。

## 文档

- `docs/signaling-upgrade.md` §2.6「发布一个版本（0.4.1 真实走过的五步）」：
  改 `VERSION` → `build-deploy.sh --arch both` → `build-upgrade-bundle.sh` → 发布私钥签
  `manifest.json` → 放 `/var/lib/nycdesk/upgrade/` → `--apply --dry-run` → `--apply`，
  每步后面括号里写它的"看起来成功但没生效"失败模式。
- `docs/signaling-deploy-runbook.md` §4.1：1) 处补「重装信令**不会**清空发布目录，也不会自动更新其中的
  清单/产物 —— 发布永远只是往目录里放文件」；出包示例的版本号改成 `<VERSION>` / `<当前线上版本>`。

## 验证（第六批，本分支树）

| 项 | 结果 |
|---|---|
| 门禁 `runall.py` | **10/10 PASS**（dup 19944/1332657，cap 19990，headroom 46，**baseline 未动**） |
| selftest | 44/44 |
| `gen.py --check` | 12 files（schema_rev=25） |

## 给 Captain 的下一步（签名 → 发布 → 预演 → 真跑）

```bash
# 1) 用发布私钥重签（key_id 换成发布值）
go run ./cmd/manifesttool upgrade-sign --key <发布私钥> \
  --in  C:/Users/DHL/.capy/work/nycd162-0.4.1/upgrade/manifest.unsigned.json \
  --out C:/Users/DHL/.capy/work/nycd162-0.4.1/upgrade/manifest.json --key-id <发布 key_id>
# 2) 复核：应打印 upgrade=true（--version 0.4.0）
go run ./cmd/manifesttool upgrade-verify --manifest …/manifest.json --key-id <发布 key_id> \
  --pub /opt/nycdesk/signaling/pki/upgrade-pub.pem --platform linux-amd64 --version 0.4.0 --channel prod
# 3) 放发布目录（两个 tar.gz + manifest.json）
# 4) --apply --dry-run（期望 exit 10，would_replace 指向 /opt/nycdesk/... 与 /opt/nycdesk/muxd）
# 5) --apply（会重启三个服务、断开在线会话）
```

真跑后 `--check` 应回到 `current_version=0.4.1` / `upgrade_available=no`；
若中途失败：码 4 = 已回滚（看日志可重试一次）、5 = 回滚失败（人工）、6 = 先 `--recover`。

# 第七批（2026-12-07，生产 `--apply` 失败后的修复）：`SHA256SUMS` 解析

## 现场与根因

生产第一次真 `--apply` 失败，**没有碰任何线上文件**：

```
APPLY-FAILED: upgradeapply: 解包失败: SHA256SUMS 提到 *bin/muxd-linux-amd64，但包里没有它
```

包内清单是打包脚本的 `cd stage && sha256sum bin/* > SHA256SUMS` 生成的，`sha256sum` 在
MSYS/Windows 上默认输出**二进制模式**：`<hex> *bin/muxd-linux-amd64`。第一版解析器用
`strings.Fields` 取第二段，`*` 被当成文件名的一部分，于是"包里没有它"。

**为什么测试没抓到**：用例里的 `SHA256SUMS` 是手写的（`<hex>  ./bin/x`，文本模式、带 `./`），
而生产者的输出是 `sha256sum` 的二进制模式 —— **生产者和消费者各自被单独测过，接缝没人测**。
这正是本仓库那条老教训（"夹具和实现错在同一个假设上"）的翻版：两边对同一个格式做了不同假设。

**顺带发现的第二个潜在 bug**（写测试时才暴露）：MSYS 的 `sha256sum` 会把路径回显成
`bin\muxd-linux-amd64`，且因为文件名含反斜杠，coreutils 会给**整行**加前导 `\`、把名字里的
`\` 转义成 `\`。也就是说 **Windows 打包机产出的包，在 Linux 上同样装不了**。一并修了。

## 改法

- `internal/upgradeapply/sums.go`（新文件）：`sumsEntry` 一次收全三种写法 ——
  文本模式 `<hex>  bin/x`、二进制模式 `<hex> *bin/x`、coreutils 转义行（前导 `\` +
  `\`/`\n`/`\r` 转义），并把 `\` 归一成 `/`（tar 成员名永远是 `/`）。
  `verifySumsFile` 改为调用它，摘要必须是 64 位小写 hex，`SHA256SUMS` 自身与注释/空行跳过。
- `internal/upgradeapply/apply.go`：预检失败（下载校验 / 解包 / 包内摘要）统一走
  `cleanupPreflight` —— 清掉 staging，**并且删掉自己刚建出来的空 `<install-dir>/upgrade/`**
  （`os.Remove` 只删空目录；journal 还没写，删是安全的）。生产上那次失败留下了一个 root 所有的
  空 `upgrade/`，运维看不出它是不是"升到一半"。
- `internal/upgradecmd/main.go`：新增退出码 **7 = 产物包不可用**（tarball 与清单 size/sha 不符、
  解包失败、包内 `SHA256SUMS` 对不上），语义是"线上文件一个没换、单元一次没重启"，
  与 **4（已回滚）/5（回滚失败）/6（半升级态）** 分开；判定放在回滚判断**之后**。
- 文档：`docs/signaling-upgrade.md` 退出码表加 7、§2.4 写清两种 `SHA256SUMS` 格式与预检失败行为；
  runbook 的退出码行同步。

## 红→绿

1. **解析器**（变异：去掉 `*` 前缀剥离，即第一版行为）——

```
--- FAIL: TestSumsEntryAcceptsBothSha256SumModes
    script_bundle_test.go:162: "...\t*bin/muxd-linux-amd64"：得到 name="*bin/muxd-linux-amd64"，期望 name="bin/muxd-linux-amd64"
--- FAIL: TestVerifySumsFileAcceptsRealSha256SumOutput
    script_bundle_test.go:198: 真 sha256sum 生成的清单必须能核对通过，实际：upgradeapply: 解包失败: SHA256SUMS 提到 *bin/muxd-linux-amd64，但包里没有它
--- FAIL: TestApplySucceedsWithScriptGeneratedBundle
    script_bundle_test.go:214: 由打包脚本同构产物驱动的升级必须成功，实际：upgradeapply: 解包失败: SHA256SUMS 提到 *bin/signaling-linux-amd64，但包里没有它
```

第二条与第三条**逐字复现了生产报错**，说明这条用例真的在测那条接缝。

2. **清理空 work 目录**（变异：不删自建目录）——
`script_bundle_test.go:261: 预检失败应把自建的空 work 目录一起删掉，实际：<nil>`。
3. **退出码 7**（变异：把"包坏了"并回可重试档）——
`main_test.go:222: wrap: upgradeapply: 解包失败：期望 7，实际 1`。

## 新增用例（生产者 × 消费者）

`internal/upgradeapply/script_bundle_test.go`：

- `TestSumsEntryAcceptsBothSha256SumModes`：六种写法（文本/二进制/`./`/tab/CRLF/两种前缀叠加）+ 五种坏行；
- `TestVerifySumsFileAcceptsRealSha256SumOutput`：**真的调用 `sha256sum`** 生成清单再核对，
  并反向断言"内容对、摘要错必须报错"（否则这条"通过"是空断言；找不到 `sha256sum` 的机器上明说 SKIP）；
- `TestApplySucceedsWithScriptGeneratedBundle`：用 `sha256sum` + 与脚本同构的 tarball（`bin/` +
  `SHA256SUMS` + `VERSION`）在假 install dir / 假 systemctl 上跑**完整 Apply**，断言三个文件都替换、
  三个单元都重启、journal 终态 `healthy`、staging 清理；
- `TestApplyBundleFailureLeavesInstalledBinariesUntouched`：包内清单提到一个不存在的成员 →
  断言 `ErrUnpack`、**Runner 零调用（单元没被碰）**、三个二进制内容仍是旧值、**没有 journal**、
  自建的空 `upgrade/` 已删除。

## 验证（第七批，本分支树，main `1083aac1` + 本批）

| 项 | 结果 |
|---|---|
| signaling 全量 `go test ./...` | 18 包全 ok |
| `upgradeapply`/`upgradecmd`/`app` `-race` | 三个包全 ok |
| 门禁 `runall.py` | **10/10 PASS** |
| selftest | 44/44 |
| `gen.py --check` | 12 files（schema_rev=25） |
| dup | **19772/1341716，cap 20126，headroom 354（PASS）** |

dup 比上一批 **下降**（19944 → 19772，headroom 19→354，其中也有 main 上 163/165 合并的影响）：
本批把 `apply_test.go` 里重复的"新二进制内容"抽成 `newContents()` 共用。基线按门禁要求刷新
（`--update-baseline` + 重签 lock，why 写明"阈值未改、数字下降"）。

## 给生产复跑的口径

- 0.4.1 的 tarball/清单**不用重打也不用重签**：这次失败在"解包器读不懂包内清单"，
  产物本身没问题；换上新二进制（`VERSION` 仍是 0.4.1）后直接 `--apply` 即可。
- 若还要复核：`--apply` 失败时先看退出码 —— **7 = 包坏了（线上没动）**，4 = 已回滚，5 = 人工，6 = 先 `--recover`。
