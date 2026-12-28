# NYCDesk 发布流程（W5.3）

本文件是打包与发布的唯一说明。产物生成脚本在 `packaging/**`，CI 在
`.github/workflows/release.yml`。**当前状态见 [`DOC/STATUS.md`](../DOC/STATUS.md)**，
本文只写稳定的流程与判定，不写「现在到哪一步」。

## 0. 每次交付必须做三件事

一次交付算完成，必须同时满足下面三条；缺任何一条都不算交付。理由很具体：交付包附件里没有一页
「这版修了什么」时，用户看到的只有版本号变了，他没法判断该不该升级。

1. **升版本**：改仓库根 `VERSION`，并按 `chore(release): 版本 X -> Y（versionCode Z）` 提交。
   Android 的 `versionCode` 由 `VERSION` 推导（`major*10000 + minor*100 + patch`，见
   `apps/android/app/build.gradle.kts` 文件头），不要手写第二份版本事实源。
2. **出 CHANGELOG 段**：`bash tools/release/changelog.sh <新版本>` 重生成 `CHANGELOG.md`，
   该版本段必须有实质条目（每条带短 sha，能对上 `git log`），随仓库提交。
   用户视角的前后数字写进 `docs/release-notes/<新版本>.md`（一版一页，见 §2.5），一起提交。
3. **打注解 tag**：`git tag -a v<版本> -m "NYCDesk <版本>（versionCode Z）"`。
   实施线程只在本机打，**不 push**；推送与合并由负责合并的人做。

交付时把 `bash tools/release/notes.sh <版本>` 的输出直接贴给用户：它就是第 2 条那段，
并在生成时核对第 1、3 条真的做了（见 §2.5）。

## 1. 版本号

- 唯一版本事实源是仓库根 `VERSION`（当前 `0.6.2`）：Android 的 `versionName` 直接读它，`versionCode` 由它推导。
- Windows portable 脚本的 `-Version` 默认直接读取根目录 `VERSION`，避免第二份版本事实源；CI 仍显式读取该文件并传参。验收构建必须带 `-RequireDesktop`，桌面 GUI 缺失时直接失败，不允许退化为 CLI-only。
- MSIX 的 `Identity/@Version` 由脚本归一成四段数字（`0.5.3` → `0.5.3.0`，见 `packaging/windows/build-msix.ps1`）。
- 不引入第二份版本事实源：协议版本仍在 `protocol/schema/protocol.toml`，SBOM 读取它并单独记一条组件。

## 2. CHANGELOG 与 tag

`CHANGELOG.md` 是**生成物**，唯一真源是根目录的 `cliff.toml` 加真实的提交历史。
不要手改 `CHANGELOG.md`：下一次生成会覆盖它，而「这版修了什么」就变成没人守的一句话。

### 2.1 装 git-cliff

需要 git-cliff 2.14（本机实测 2.14.2）。二选一：

- 从 GitHub Releases 取 `git-cliff-2.14.2-x86_64-pc-windows-msvc.zip`，解压后把 `git-cliff.exe` 放进 PATH
  （本机下载实测 sha256 `6ece2112b3f4af462190ecbea4aeb1315fff6af415629b597f84319073c31131`）；
- 不装也行：`GIT_CLIFF=<可执行文件路径> bash tools/release/changelog.sh`。
- **本机现实（2026-12-10）**：这台机器 PATH 里没有 `git-cliff`，且到 `github.com` 的 HTTPS 不通，
  上面的 zip 下载不了。要出 CHANGELOG 只能用已有的可执行文件显式指定：
  `GIT_CLIFF=/path/to/git-cliff.exe bash tools/release/changelog.sh <版本>`。
  没有可执行文件时脚本会以退出码 2 报「找不到 git-cliff」，不会静默生成空 CHANGELOG。
- **版本只钉一处**：`tools/release/changelog.sh` 顶部的 `CLIFF_PIN`（`2.14.2`），
  `tools/ci/changelog_gate.sh` 从这里读同一个数。版本不符时脚本**以退出码 2 报
  「git-cliff 版本不符：需要 2.14.2，实际 X」**，不会继续拿别的版本生成再去比——
  同一条命令换个版本，段落布局与空行就不同，`--check` 会把它误报成「CHANGELOG 被手改」。

### 2.2 生成与校验

```bash
# 还没打 tag 的新版本：下界 = 最新 tag，上界 = HEAD
bash tools/release/changelog.sh 0.5.4

# 打完 tag 之后按已有 tag 全量重生成（发布后自检）
bash tools/release/changelog.sh

# 只校验：重生成到临时文件，与入库的 CHANGELOG.md 逐字节比对，不一致退出 1
bash tools/release/changelog.sh --check

# 干净检出里没有「本版 tag」时的校验（CI 的分支构建就是这种状态）
# 只把已打 tag 的历史段当后缀与 CHANGELOG.md 逐字节比对，最新一段（还没 tag 的）不比对
bash tools/release/changelog.sh --check-suffix
```

为什么不直接 `git-cliff -o CHANGELOG.md`：git-cliff 按 tag 切版本，而本仓库从 0.5.x 才开始打版本 tag。
只要最老的 tag 是 `v0.4.1` 这种锚点，一条命令就会把它之前的全部历史算进 0.5.0 那一段。
所以生成脚本按 `上一个 tag..本 tag` 逐段生成再拼起来。

「本版 tag」是边界的一部分：CHANGELOG.md 的最新一段按它切，tag 只在本地、没推到 origin 时，
干净检出（CI）里根本复现不出这一段。所以门禁在这种情况下**不退化成整道跳过**，而是
`--check-suffix`：历史段照字节比对（手改、旧工具重生成都会红），并明确把「本版段不比对」
写进日志。本条是 2026-12-12 `integ/20261212-b` 的实测——CI 上 `changelog` check 判红的真正原因
不是工具版本，而是 `v0.6.0` 的 tag 只在开发者本机。

**只有 HEAD 可达的 tag 参与分段。** 生成脚本原本用 `git tag -l` 枚举**所有** tag，于是
「先打在别的分支/整合线上、还没进本分支」的版本也会被切成一段，`--check` 要求本分支的
`CHANGELOG.md` 收录那段——一份完全正确的文件被判红（2026-12-12 实测：`v0.6.1` 的 tag 先推到
origin，main 上每个 PR 的 `checks` 都红在这条）。所以：

- `tools/release/changelog.sh` 用 `git tag --merged HEAD -l` 枚举，不可达的 tag 不参与分段；
- `tools/ci/changelog_gate.sh` 判「本版 tag 在不在检出里」时用 `git merge-base --is-ancestor`，
  不是「origin 上有没有这个 ref」；
- 这两条各有一条回归用例（`tools/test/changelog_gate_test.py`）：不可达 tag **不许**造成红，
  手改历史段**必须**仍然红。门禁每次运行都会真实执行它们。

### 2.3 分组与隐藏

分组、隐藏规则都在 `cliff.toml` 的 `commit_parsers` 里，改完重生成，不要在生成物上手改。

| 分组 | 匹配的主行 |
|---|---|
| 新功能 | `feat...` |
| 修复 | `fix...` |
| 性能 | `perf...` |
| 重构 | `refactor...` |
| 文档 | `docs...` |
| 合并批次 | `merge: ...` / `merge(scope): ...` |
| 发布 | `chore(release)...` / `release...` |
| 其他 | 以上都不匹配的（兜底，不静默丢条目） |

默认隐藏的**纯内部提交**：

| 形态 | 为什么隐藏 |
|---|---|
| `chore(ci)` / `chore(metrics)` / `chore(android)` / `chore(refactor)` | 重签 dup 基线、刷指标，不是交付内容 |
| `test(...)` | 测试自身的改动 |
| `docs(report)` / `docs(reports)` / `docs(STATUS)` / `docs(NYCD-...)` / `<工单> 报告` | 报告与状态文档的修订 |
| `Merge branch` / `merge: main` / `merge(main)` / `merge: 版本` | 同步 main、版本合并，不带交付语义 |
| `release: VERSION 0.4...` | 0.5 线之前的历史版本收口（v0.4.1 被重切过一次，落在 0.5.0 的区间里） |

### 2.4 tag 清单

本轮补齐的版本 tag（之前仓库里没有任何版本 tag，`git tag` 只有 `archive/*` 与 `backup-*` 两个非版本命名空间）：

| tag | 落点 | 理由 |
|---|---|---|
| `v0.4.1` | `10365817` release: VERSION 0.4.1（NYCD-162 归档） | 0.5.0 段的区间下界。没有它，git-cliff 会把 0.5.0 之前的全部历史算进 0.5.0 |
| `v0.5.0` | `73b2bb62` merge: NYCD-191 收尾（…版本 0.5.0/500） | 主干上第一个携带 `VERSION=0.5.0` 的合并提交 |
| `v0.5.1` | `ef0108bc` merge: NYCD-197 版本 0.5.1 / 501 | 同上，0.5.1 |
| `v0.5.2` | `d892bc72` merge: 版本 0.5.2 / 502 | 同上，0.5.2 |
| `v0.5.3` | `68f2d468` chore(release): 版本 0.5.2 -> 0.5.3（versionCode 503） | 同上，0.5.3（历史 tag） |
| `v0.5.4` | `9753e788` chore(release): 版本 0.5.3 -> 0.5.4（versionCode 504） | 同上，0.5.4（COL-230 批交付版本，历史 tag） |
| `v0.5.5` | `a5daea2c` chore(release): 版本 0.5.4 -> 0.5.5（versionCode 505） | 同上，0.5.5（历史 tag） |

0.5.6 – 0.5.9 只做了 `chore(release)` 版本号递增，**没有打 tag**（用户 2026-11-26 起暂不同步 GitHub）：

| 版本 | 落点（`chore(release)` 提交） | 说明 |
|---|---|---|
| 0.5.6 / 506 | `cebd1ecc` | 版本号递增 |
| 0.5.7 / 507 | `fcc2ecf3` | 版本号递增 |
| 0.5.8 / 508 | `e96e2afa` | 版本号递增 |
| 0.5.9 / 509 | `d904879c` | 版本号递增（COL-244 之后的交付版本） |

tag 打在 `chore(release)` 那个提交上，而不是打在写 CHANGELOG 的提交上：CHANGELOG 的提交是
「描述这次交付」，不是「这次交付的代码」；它若进了区间，下次重生成时这一版条目里就会多出一条
写 CHANGELOG 的自我引用。这样做的代价是 tag 的树里没有 `CHANGELOG.md`，它随仓库在 tag 之后补齐。

### 2.5 交付要点（人工，一版一页）

生成的条目是「提交主行」，说得出改了什么，说不出用户视角的前后数字（`358 → 172 ms`、
`−12 → −3 dBFS` 这种对比，以及「这条修复从哪一版开始有」）。这类话放在
`docs/release-notes/<版本>.md`，一版一份，生成时插在该版本标题之后，标成「交付要点」：

```bash
docs/release-notes/0.5.4.md     # 3 条：延迟、响度、长驻监听（含 0.5.3 落地的说明）
```

- 它是**生成输入**，不是生成物：改它就重跑 `changelog.sh`，不要手改 CHANGELOG。
- 只有需要给用户解释「这版最该知道什么」的版本才写；没有这个文件就没有这一段。
- 条目里不写短 sha（那部分由提交条目负责），写用户看得懂的事实与数字，数字必须能在同一版的报告里查到。

### 2.6 交付说明（notes.sh）

```bash
bash tools/release/notes.sh 0.5.3      # 输出该版本的 markdown 段，末尾带一行版本事实
```

它不是简单的截取：产出之前会核对三件事，任何一件不成立就退出 1 并打印原因。

1. `v<版本>` 这个 tag 存在，且是**注解 tag**（轻量 tag 没有作者、日期与说明，事后分不清是谁在哪个树上打的）；
2. tag 树里的 `VERSION` 与参数一致，并按 `major*10000 + minor*100 + patch` 算出 `versionCode` 印在末行；
3. `CHANGELOG.md` 有该版本段、段里至少一条条目，且每条尾巴上的短 sha 都落在「上一个版本 tag..本 tag」区间。

## 3. 产物矩阵

| 平台 | 渠道 | 脚本 | 产物 |
|---|---|---|---|
| Windows | portable | `packaging/windows/build-portable.ps1` | `packaging/dist/nycdesk-<ver>-win-x64-portable.zip`（另产同名 `.7z`，LZMA2 固实，py7zr 可用时）、`nycdesk-<ver>-win-x64-tools.zip`（信令工具，独立交付）+ `SHA256SUMS.txt` |
| Windows | MSIX | `packaging/windows/build-msix.ps1` | `packaging/dist/nycdesk-<ver>-win-x64.msix`（未签名） |
| Android | APK | `packaging/android/build-apk.ps1` | `packaging/dist/android/app-debug.apk` 或已签名 release APK |
| 全平台 | SBOM | `packaging/sbom/gen_cyclonedx.py` | `packaging/dist/sbom/nycdesk-<ver>.cdx.json`（CycloneDX 1.5） |

Linux 目前没有打包脚本：构建产物是 `native/host` 的 `build/linux_host/{nycdesk_host,nycdesk_client,libnycdesk_ffi.so}` 与 Flutter 桌面壳（`flutter build linux --release`），见 [`linux-host.md`](linux-host.md)。

前置：Windows 需构建 `nycdesk_host.exe`、`nycdesk_client.exe`、`nycdesk_ffi.dll`，并构建 Go `signaling-windows.exe` 与 `nycdesk-devcert.exe`；随后用 Flutter 3.29.3 构建 `nycdesk_desktop_ui.exe`。验收 portable ZIP 必须包含桌面 GUI、native runtime 和验收清单；信令工具与开发证书工具不再内置（解压 ~10.9MB），随独立 tools zip 交付，包内 `scripts\fetch-tools.ps1` 负责安装，`Start-NYCDesk-TestServer.ps1` 缺工具时自动装一次——「能跑测试服务器」的能力不丢。

## 4. 构建命令

```powershell
# Windows portable + 生命周期证据
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1 -Version 0.6.2 -RequireDesktop
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/verify-portable-lifecycle.ps1

# Windows MSIX（无 makeappx 时以 DEFERRED 退出）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-msix.ps1 -Version 0.6.2

# SBOM
python packaging/sbom/gen_cyclonedx.py --version 0.6.2

# Linux 目前只有构建（见 docs/linux-host.md），没有打包脚本
# Android（在对应平台上）
powershell -File packaging/android/build-apk.ps1 -Variant debug
```

退出码约定：`0` 成功；`1` 失败；`2` 前置失败；`3` `DEFERRED`（缺工具链/产物，不算 PASS）。

## 5. 安装 / 卸载 / 升级 / 回滚判定

### portable（本机可全量验证）

| 项 | 判定 |
|---|---|
| 安装 | 解压 zip → 包内 `VERSION` 与版本一致 → 桌面 GUI、host/ffi/CA 齐全，逐文件 SHA-256 与 `MANIFEST.txt` 一致；信令工具用 `scripts\fetch-tools.ps1 -FromZip <tools zip>` 安装（verify-portable 第 3 步自动执行） |
| 升级 | 用新版本 zip 覆盖安装目录 → `VERSION` 变成新版本 → 关键文件齐全且 SHA-256 一致 |
| 回滚 | 用旧版本 zip 覆盖回去 → `VERSION` 回到旧版本 → 关键文件齐全且 SHA-256 一致 |
| 卸载 | 删除安装目录 → 目录不存在 |

六项（install / upgrade / tools-fetch / tools-smoke / rollback / uninstall）由 `packaging/windows/verify-portable-lifecycle.ps1`
串行执行；tools-smoke 用 `-BindLoopback` 在 127.0.0.1 起测试服务器、验完即收（端口释放 + 临时证书目录删除），
不暴露局域网口、不触发防火墙弹窗。脚本每次运行把最新结果写到
packaging/evidence/portable-lifecycle/portable-lifecycle.json（属运行产物，未入库）。

### MSIX

- 构建：`makeappx pack` 成功即证明清单与布局可打包（本机脚本会自动定位 Windows SDK）。
- 安装：需要**受信任代码签名证书**与 sideloading/开发者模式；本仓库当前没有发布证书，
  因此「MSIX 安装/卸载/升级/回滚」标 `DEFERRED`，解锁条件：取得证书并在目标机导入
  `TrustedPeople` 后，用 `signtool sign` + `Add-AppxPackage` 复跑同样的四步。

### 崩溃转储（WER LocalDumps）

`nycdesk_desktop_ui.exe` 没有自己的崩溃处理器；`nycdesk_host.exe` 的进程内处理器只在它能接住的异常上生效。
系统级兜底由 `packaging/windows/install-wer-dumps.ps1` 配置（管理员运行，幂等）：

| 注册表项 | 值 |
|---|---|
| `HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\nycdesk_desktop_ui.exe` | `DumpFolder=C:\ProgramData\NYCDesk\dumps`、`DumpType=1`（mini）、`DumpCount=10` |
| `...\LocalDumps\nycdesk_host.exe` | 同上 |

`DumpType=1` 是 mini dump（栈/线程/模块足够定位崩溃点）；需要完整内存时传 `-DumpType 2`。
脚本同时创建转储目录并给 `BUILTIN\Users` 修改权限（WER 以崩溃进程的用户身份写盘，并按 `DumpCount` 轮转旧文件）。
`-WhatIf` 只打印计划、不写注册表，可在非管理员下先看一遍。

**敏感数据与目录假设（NYCD-356 F-20）**：`C:\ProgramData\NYCDesk\dumps` 是共享目录，`BUILTIN\Users`
的修改权限意味着同机普通用户可以读取或删除转储；minidump 可能包含进程内存里的配对码、TLS 会话材料等敏感数据。
当前定位是开发/单用户机；多用户机器应收紧该目录 ACL（只给 Administrators/SYSTEM 读，写入按需最小授权）
或改用每用户 `%LOCALAPPDATA%` 目录，并在排障后清理转储。

### Linux / Android

- Linux：没有打包脚本（原脚本依赖的 `nycdesk_peer` 从未在 Linux 侧存在，已删除）。当前构建产物为 `build/linux_host/{nycdesk_host,nycdesk_client,libnycdesk_ffi.so}`（`native/host`，见 [`linux-host.md`](linux-host.md) §2）与 Flutter 桌面壳 `flutter build linux --release`。
- Android：debug 变体可本地构建；release 签名需要 `app/build.gradle.kts` 的 `signingConfigs`（W4 范围），
  缺失时脚本 `DEFERRED`。真机安装/卸载需 `adb` 与真机（W4.4）。

## 6. SBOM

- 格式：CycloneDX 1.5 JSON，随包发布（`packaging/dist/sbom/`）。
- 组件：包内每个可执行文件一条 `application` 组件（含 SHA-256）、文档一条 `file` 组件，
  外加协议事实源一条 `data` 组件（版本取 `protocol.toml`）。
- 信令工具随独立 tools zip 交付，不另出 SBOM：其完整性由同批 `SHA256SUMS.txt` 覆盖；
  portable 包的组件清单随包内容自动增减。
- 不伪造第三方版本：OS 组件（Schannel/Media Foundation）与系统运行库不在包内，故不列为组件。

## 7. CI 与合并门禁

- **合并只认远端 `.github/workflows/ci.yml` 的 8 个 check**：`checks`、`go`、`android-unit`、
  `flutter-desktop`、`flutter-build`、`native-mingw`、`native-msvc`、`linux-media-transport`。每个 job 的步骤、版本 pin、
  超时与排障入口见 [`ci.md`](ci.md)。
- 本机入口 `bash tools/ci/ci_local.sh` 跑的是与 ci.yml **同一份** `tools/ci/steps.json`，用来复现 CI 红；
  `python tools/ci/runall.py` 是 local mirror of ci steps。**本机结果（包括 runall 全绿）不构成放行依据。**
- 静态检查（detekt / ktlint / ruff）在 `.github/workflows/lint.yml`（COL-237），不在 ci.yml 重复；
  发布打包在 `release.yml`（见下），同样不重复。
- 失败定位：日志里先找 `GATE <名字>=FAIL detail=…` 与紧随其后的 `LOG build/ci/logs/<step>.log`，
  再取 artifact `logs-<job>`。同一条命令可在本机用 `bash tools/ci/ci_local.sh --job <job>` 复现。
- 远端从未执行过：首次推送分支后若 Actions 页没有运行记录，按 [`ci.md`](ci.md) §6 检查
  仓库的 Actions 权限与账户计费（私有仓库按分钟计费，额度用尽时 workflow 静默不执行）。

`.github/workflows/release.yml`：

- 触发：推送 `main` 或手动 `workflow_dispatch`；只生成短期 Actions 验收 artifacts，不创建公开 GitHub Release。
- `windows-native`：在 `windows-2025` 构建 MSVC native runtime，并构建 `signaling-windows.exe` / `nycdesk-devcert.exe`。
- `windows-portable`：在 `windows-2022` 下载 native 产物，先 `pip install py7zr==1.1.5`（.7z 产物用），使用固定 Flutter 3.29.3 构建完整 Windows GUI；`-RequireDesktop` 强制 GUI 存在，再打 portable ZIP / `.7z` / tools ZIP 与 CycloneDX SBOM。
- `android-package`：固定 JDK 17 / Android SDK 34 构建 debug APK 并生成 SHA-256。
- Linux 不属于本轮 Windows + Android 真机验收范围，暂不运行 Linux 打包车道。
- **公开 Release 暂停**：本轮 Windows 为未签名 portable、Android 为 debug 签名 APK；不得作为正式发布附件。取得生产签名配置并完成发布验收前，不启用自动 GitHub Release。

Windows ZIP 内的 `Start-NYCDesk-TestServer.ps1` 会在用户本机生成开发 CA 与 TLS 1.3 信令服务，供 Android 与 Windows 在同一可信 LAN 完成配对和连接。

> 本 workflow 尚待本次 PR 合并后首次远端实跑；Actions artifacts 未实际生成前，不宣布安装包交付完成。

## 8. 发布检查单

1. 远端 CI（`.github/workflows/ci.yml`）8 个 required check 全绿；本机 `bash tools/ci/ci_local.sh` 只是镜像
   （`python tools/ci/runall.py` 是其中一步，不作为放行依据；道数看 [`DOC/STATUS.md`](../DOC/STATUS.md) §2）。
2. `run_matrix.ps1 -Direction w-w` 五段 PASS（其余方向按 `DEFERRED` 记录）。
3. `longrun_matrix.ps1 -Direction w-w -Minutes 30` PASS。
4. portable 生命周期四步 PASS；SBOM 已生成且组件数与包内文件一致。
5. MSIX / Linux / Android 的 `DEFERRED` 项在发布说明里逐条写明解锁条件。
6. `bash tools/release/changelog.sh --check` 通过（CHANGELOG 与 `cliff.toml` + 提交历史一致）。
7. `bash tools/release/notes.sh <版本>` 能产出交付段，且它内部的 tag / VERSION / 条目归属三项核对全过。
