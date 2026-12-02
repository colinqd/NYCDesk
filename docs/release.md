# NYCDesk 发布流程（W5.3）

本文件是打包与发布的唯一说明。产物生成脚本在 `packaging/**`，CI 在
`.github/workflows/release.yml`。**当前状态见 [`DOC/STATUS.md`](../DOC/STATUS.md)**，
本文只写稳定的流程与判定，不写「现在到哪一步」。

## 1. 版本号

- 版本号由打包脚本参数给出（默认 `0.1.0-w5`），出现在包内 `VERSION` 与 SBOM `metadata.component.version`。
- MSIX 的 `Identity/@Version` 由脚本归一成四段数字（`0.1.0-w5` → `0.1.0.0`）。
- 不引入第二份版本事实源：协议版本仍在 `protocol/schema/protocol.toml`，SBOM 读取它并单独记一条组件。

## 2. 产物矩阵

| 平台 | 渠道 | 脚本 | 产物 |
|---|---|---|---|
| Windows | portable | `packaging/windows/build-portable.ps1` | `packaging/dist/nycdesk-<ver>-win-x64-portable.zip` + `SHA256SUMS.txt` |
| Windows | MSIX | `packaging/windows/build-msix.ps1` | `packaging/dist/nycdesk-<ver>-win-x64.msix`（未签名） |
| Linux | tarball / AppImage | `packaging/linux/build-linux.sh` | `nycdesk-<ver>-linux-x64.tar.gz`；`--appimage` 额外产 `.AppImage` |
| Android | APK | `packaging/android/build-apk.ps1` | `packaging/dist/android/app-debug.apk` 或已签名 release APK |
| 全平台 | SBOM | `packaging/sbom/gen_cyclonedx.py` | `packaging/dist/sbom/nycdesk-<ver>.cdx.json`（CycloneDX 1.5） |

前置：Windows 需先 `bash tools/build/build_win_media.sh` 产出 `build/win_media/*.exe`。

## 3. 构建命令

```powershell
# Windows portable + 生命周期证据
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1 -Version 0.1.0-w5
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/verify-portable-lifecycle.ps1

# Windows MSIX（无 makeappx 时以 DEFERRED 退出）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-msix.ps1 -Version 0.1.0-w5

# SBOM
python packaging/sbom/gen_cyclonedx.py --version 0.1.0-w5

# Linux / Android（在对应平台上）
bash packaging/linux/build-linux.sh --appimage
powershell -File packaging/android/build-apk.ps1 -Variant debug
```

退出码约定：`0` 成功；`1` 失败；`2` 前置失败；`3` `DEFERRED`（缺工具链/产物，不算 PASS）。

## 4. 安装 / 卸载 / 升级 / 回滚判定

### portable（本机可全量验证）

| 项 | 判定 |
|---|---|
| 安装 | 解压 zip → 包内 `VERSION` 与版本一致 → `nycdesk_peer.exe --help` 退出码 0 |
| 升级 | 用新版本 zip 覆盖安装目录 → `VERSION` 变成新版本 → 仍可运行 |
| 回滚 | 用旧版本 zip 覆盖回去 → `VERSION` 回到旧版本 → 仍可运行 |
| 卸载 | 删除安装目录 → 目录不存在 |

四项由 `packaging/windows/verify-portable-lifecycle.ps1` 串行执行并写
`packaging/evidence/20261125/portable-lifecycle.json`。

### MSIX

- 构建：`makeappx pack` 成功即证明清单与布局可打包（本机脚本会自动定位 Windows SDK）。
- 安装：需要**受信任代码签名证书**与 sideloading/开发者模式；本仓库当前没有发布证书，
  因此「MSIX 安装/卸载/升级/回滚」标 `DEFERRED`，解锁条件：取得证书并在目标机导入
  `TrustedPeople` 后，用 `signtool sign` + `Add-AppxPackage` 复跑同样的四步。

### Linux / Android

- Linux：需先在 Linux 上构建出 `build/linux_media/nycdesk_peer`（W3.2–W3.5），否则脚本 `DEFERRED`。
- Android：debug 变体可本地构建；release 签名需要 `app/build.gradle.kts` 的 `signingConfigs`（W4 范围），
  缺失时脚本 `DEFERRED`。真机安装/卸载需 `adb` 与真机（W4.4）。

## 5. SBOM

- 格式：CycloneDX 1.5 JSON，随包发布（`packaging/dist/sbom/`）。
- 组件：包内每个可执行文件一条 `application` 组件（含 SHA-256）、文档一条 `file` 组件，
  外加协议事实源一条 `data` 组件（版本取 `protocol.toml`）。
- 不伪造第三方版本：OS 组件（Schannel/Media Foundation）与系统运行库不在包内，故不列为组件。

## 6. CI

`.github/workflows/release.yml`：

- 触发：推送 `v*` 标签或手动 `workflow_dispatch`。
- `windows-portable`：MSVC 构建 → portable zip →（尽力）MSIX → 上传。
- `linux-package`：CMake 构建 common/linux_media → `packaging/linux/build-linux.sh`（缺产物时按 DEFERRED 记录，不红）。
- `android-package`：`assembleDebug` → 上传 APK。
- `sbom`：下载 portable 包 → 生成 SBOM 并上传。
- `release`：汇总产物创建 GitHub Release。

> 该 workflow 尚未在远端运行过；首次推送标签后需补运行链接，未跑不算通过。

## 7. 发布检查单

1. `python tools/ci/runall.py` 全 PASS（道数与实测值看 [`DOC/STATUS.md`](../DOC/STATUS.md) §2）。
2. `run_matrix.ps1 -Direction w-w` 五段 PASS（其余方向按 `DEFERRED` 记录）。
3. `longrun_matrix.ps1 -Direction w-w -Minutes 30` PASS。
4. portable 生命周期四步 PASS；SBOM 已生成且组件数与包内文件一致。
5. MSIX / Linux / Android 的 `DEFERRED` 项在发布说明里逐条写明解锁条件。
