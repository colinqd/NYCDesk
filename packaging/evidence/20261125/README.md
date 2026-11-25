# W5.3 打包与发布 —— 证据（2026-11-25）

- 范围：Windows portable / MSIX、Linux 脚本、Android 脚本、CycloneDX SBOM、发布文档与 CI
- 结论：portable 打包与生命周期四步 **PASS**；SBOM **PASS**；MSIX **可构建（未签名，安装 DEFERRED）**；
  Linux **DEFERRED**（无 Linux peer 产物）；Android **脚本已交付，构建证据见下方/待补**。

## 1. 一句话结论

Windows portable 渠道已可完整验证「安装 → 升级 → 回滚 → 卸载」四次，SBOM 随包生成；
MSIX 能打出未签名包但装不了（缺证书）；Linux/Android 的脚本按环境如实返回 `DEFERRED`，没有伪造产物。

## 2. 交付与任务书对照（W5.3）

| 任务要求 | 交付 | 结果 |
|---|---|---|
| Windows MSIX | `packaging/windows/msix/AppxManifest.xml` + `build-msix.ps1` | 已构建 `nycdesk-0.1.0-w5-win-x64.msix`（未签名） |
| Windows portable | `packaging/windows/build-portable.ps1` | `nycdesk-0.1.0-w5-win-x64-portable.zip`（438,711 B） |
| Linux AppImage/tar | `packaging/linux/build-linux.sh` | 脚本就绪；缺 `build/linux_media/nycdesk_peer` → DEFERRED(3) |
| Android 签名 APK | `packaging/android/build-apk.ps1` | debug 已构建（`app-debug.apk`）；release 缺 signingConfigs → DEFERRED(3) |
| 安装/卸载/升级/回滚各一次 | `packaging/windows/verify-portable-lifecycle.ps1` | 四步 PASS（见 §3） |
| CycloneDX SBOM 随包 | `packaging/sbom/gen_cyclonedx.py` | `nycdesk-0.1.0-w5.cdx.json`（7 组件） |
| 发布文档 / CI | `docs/release.md`、`.github/workflows/release.yml` | 已交付；workflow 未在远端运行 |

## 3. 验收原始输出

### 3.1 portable 生命周期（`portable-lifecycle.json`）

```json
"status": "PASS",
"zip_a_sha256": "38bcfd789a876fc85385bd5c2afdeecb619df4cf558c2030b5697aabddaef0d2",
"zip_b_sha256": "c2f4ecfdb911b116ab7472081b7fc6ebc056b3777fd65687e51414ee1d3ca789",
"steps": [
  {"step":"install","ok":true,"detail":"version=0.1.0-w5 peer=rc=0 usage=True"},
  {"step":"upgrade","ok":true,"detail":"version=0.1.1-w5 peer=rc=0 usage=True"},
  {"step":"rollback","ok":true,"detail":"version=0.1.0-w5 peer=rc=0 usage=True"},
  {"step":"uninstall","ok":true,"detail":"dir_exists=False"}
]
```

### 3.2 产物指纹

| 产物 | 大小 / SHA-256（本次构建） |
|---|---|
| `nycdesk-0.1.0-w5-win-x64-portable.zip` | 438,712 B / `43e09646e5203de9f4f8b39ce49557d3d218208a960f66cfcafa55ee2070e7b6` |
| `nycdesk-0.1.0-w5-win-x64.msix` | 438,408 B / `567e0ca0466491f6aec354873043f423bad25b10685ba058101d055594332e32` |
| `sbom/nycdesk-0.1.0-w5.cdx.json` | 2,300 B / `efada5652ae2dc50ce77373df6937499ac1f5e5f034d4733a492f8ee0270f669` |

> 两个包的哈希都**不是**逐次可复现的：portable 的 `MANIFEST.txt` 写入 `built_at`，
> MSIX 的 zip 条目带打包时间。要校验请以本次构建目录里的 `SHA256SUMS.txt` /
> `msix-build.out` 为准，不要跨次比对哈希。

原始构建输出：`msix-build.out`（makeappx 打包 7 个文件成功）、`linux-build.out`（DEFERRED 原因 + rc=3）。

### 3.3 Linux / Android 的 DEFERRED

```
$ bash packaging/linux/build-linux.sh
DEFERRED: 缺少 /d/MyProg/NYCDesk/build/linux_media/nycdesk_peer（W3 仅基础层，无 Linux peer 可执行文件）
解锁条件：W3.2–W3.5 落地并在 Linux 上构建出 nycdesk_peer 后重跑本脚本
rc=3
```

```
$ powershell -File packaging/android/build-apk.ps1 -Variant release
DEFERRED: release 签名需要 keystore + app/build.gradle.kts 的 signingConfigs（W4 范围）
```

### 3.4 Android debug APK（可构建部分）

```
$ powershell -File packaging/android/build-apk.ps1 -Variant debug
BUILD SUCCESSFUL in 23s
apk=D:\MyProg\NYCDesk\packaging\dist\android\app-debug.apk
sha256=4a339304b9fd770fddd1592d17bf51b27497e794cc24947c5fbed77965c3cb65
```

该 APK 用 debug key 签名，**没有**安装到设备（`adb devices` 为空）；release 签名属 W4 范围。

## 4. 未覆盖与阻塞

- **MSIX 安装未验证**：包未签名，安装需受信任证书 + sideloading/开发者模式；本环境无发布证书、
  也不具备静默安装策略。解锁条件：取得证书 → `signtool sign` → `Add-AppxPackage` → 复跑四步。
- **Linux 无产物**：`native/linux_media` 只有基础层，没有 peer 主程序；脚本以 DEFERRED 退出，不产假包。
- **Android release 未签名**：签名配置属 W4 范围（本卡不允许改 `apps/android/**`）；debug 变体另跑（见下）。
- **CI workflow 未在远端运行**：首次 push 标签后需补运行链接；未跑不算通过。
- **没有第三方依赖清单**：仓库不 vendor 第三方库，Schannel/Media Foundation 属 OS 组件，未虚构组件条目。

## 5. 三条复现命令

```powershell
# 1) portable 打包 + 生命周期四步
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-portable.ps1 -Version 0.1.0-w5
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/verify-portable-lifecycle.ps1

# 2) MSIX（无 Windows SDK 时 exit 3）
powershell -NoProfile -ExecutionPolicy Bypass -File packaging/windows/build-msix.ps1 -Version 0.1.0-w5

# 3) SBOM（组件数应等于包内文件数 + 1 条协议组件）
python packaging/sbom/gen_cyclonedx.py --version 0.1.0-w5
```
