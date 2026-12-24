---
status: current
as_of: 2026-12-24
owner: project-maintainer
scope: docs/ 的文档索引、真值映射与写作约定；机器检查入口是 tools/ci/docs_drift.py
---

# 文档索引与真值映射

本文件回答三件事：**每份文档说什么、谁维护、以哪份代码/文件为准**。
`docs/` 下的文档按这张表维护；新增文档必须同时在这里登记，否则视为没有真值来源。

## 0. 写作约定（`docs_drift.py` 按这些约定核对）

- **协议/消息号/字段**：只指向 `protocol/schema/protocol.toml`、`protocol/schema/errors.toml`
  或 `protocol/gen/manifest.json`，不复制完整 schema 表。当前 `schema_rev=35`、`protocol_version=2`。
  历史沿革写成 `schema_rev 6（历史）`（空格，不带等号），当前值才写 `schema_rev=35`。
- **版本/构建号**：只指向仓库根 `VERSION`（当前版本：0.6.2）。文档写当前版本时用
  `当前版本：0.6.2` / `versionName 0.6.2` / `versionCode 602`；发布说明里的历史版本要带「历史」字样。
- **相对路径**：跨仓库引用从顶层目录写起（`apps/`、`native/`、`server/`、`tools/`、`docs/`，
  以及 `README.md`、`DOC/STATUS.md`）。`net/Foo.kt` 这类“相对某个子工程”的简写无法唯一解析，
  机器检查不覆盖；写它时必须在同一句里说明根目录。
- **`file:line`**：只写真实存在的仓库相对路径；行号不得超过文件行数。
- **常量**：文档引用 `tools/ci/semantic_pairs.toml` 里的常量时，写成
  `paircode.min_length=6` 这种「稳定名=值」形式；`docs_drift.py` 会拿配对表解析出的真值核对。
  Dart ↔ Kotlin 两侧是否同值由 `semantic_sync.py` 负责，两者不重复。
- **构建产物**：`build/`、`dist/`、`.dart_tool/` 下的路径可以写，但机器检查不要求它们存在
  （它们本来就不入库）。

机器检查：

```bash
python tools/ci/docs_drift.py            # 默认 docs/**/*.md + README.md + DOC/STATUS.md
python tools/ci/docs_drift.py --json     # 机器可读
python tools/ci/docs_drift.py --selftest # 7 条“必红输入”+ 2 条反向检查
```

## 1. 当前文档

| 文档 | 说什么 | 维护者 | 以哪份代码/文件为准 |
|---|---|---|---|
| [contracts.md](contracts.md) | 五份接口契约索引、层级归属、输入约定、跨端常量真值 | project-maintainer | `protocol/schema/protocol.toml`、`protocol/schema/errors.toml`、`native/ffi/nycdesk_ffi.h` |
| [session-channels.md](session-channels.md) | 一条 TLS 会话上的五个 SendClass、媒体流、光标通道与回退 | project-maintainer | `protocol/schema/protocol.toml`、`native/common/{include/nycdesk/session,src/session}/cursor_channel.*`、`native/common/src/transport/send_queue.cpp` |
| [android-direct.md](android-direct.md) | Android 直连的字段、TOFU、失败文案与真机验收步骤 | android | `apps/android/app/src/main/java/com/nycdesk/app/net/Direct*.kt` |
| [desktop-ffi-v1.md](desktop-ffi-v1.md) | 桌面 FFI v1 的导出、事件、错误码与 ABI 版本 | windows | `native/ffi/nycdesk_ffi.h` |
| [pin-manifest.md](pin-manifest.md) | pin manifest 的签名、验签、内置多公钥与作废列表 | security | `server/signaling/internal/pinmanifest/`、`pki/manifest.json` |
| [linux-host.md](linux-host.md) | Linux 被控端的依赖、构建与 X11/VAAPI 采集 | linux | `native/linux_media/`、`native/host/` |
| [signaling-deploy-runbook.md](signaling-deploy-runbook.md) | 信令服务器部署、证书、端口与运维命令 | server | `tools/deploy/aws-ubuntu22/`、`server/signaling/` |
| [signaling-upgrade.md](signaling-upgrade.md) | 远程升级清单契约、两侧拒绝原因码与部署 | server | `server/signaling/internal/{upgrademanifest,upgradeapply}/`、`apps/android_server/.../core/UpdateManifest.kt` |
| [release.md](release.md) | 版本、CHANGELOG、tag、出包与 SBOM 流程 | project-maintainer | `VERSION`、`cliff.toml`、`tools/release/`、`packaging/` |
| [ci.md](ci.md) | 远端 CI 的 job/check 名、步骤清单、版本 pin、本地镜像入口与 CodeQL 安全扫描 | project-maintainer | `.github/workflows/ci.yml`、`.github/workflows/codeql.yml`、`tools/ci/steps.json` |
| [file-manager.md](file-manager.md) | 文件管理窗口（桌面独立窗口 + Android 全屏页）的界面口径与操作语义 | project-maintainer | `apps/desktop_ui/lib/src/file_manager/`、`apps/android/app/src/main/java/com/nycdesk/app/` |

## 2. 历史与重定向

原归档目录与重定向页已于 2026-12-24 随过期文档清理删除（NYCD-386）；历史内容可在 git 历史中查看。
`docs/release-notes/0.5.4.md`、`0.5.5.md`、`0.6.0.md` 保留：`tools/release/changelog.sh` 生成已打 tag 的历史段时硬依赖它们，删掉会让 `changelog_gate.sh` 判红。

## 3. 不在 `docs/` 的文档

- `DOC/STATUS.md`：全仓库唯一「当前状态」入口；数字必须带当轮证据。
- 根 `README.md`：稳定事实（工程纪律、四层归属、构建入口），不复制状态。
- `reports/`：批次报告与证据；2026-12-24 清理了最后提交早于 2026-12-22 的过期报告与证据说明（NYCD-386），保留的报告见目录。
- `coord/status.md`：只追加批次历史，不自称最新基线。
- 原 DOC/plan 与 DOC/NYCDesk-* 历史计划与复盘已于 2026-12-24 随过期文档清理删除（NYCD-386）；`DOC/plan/NYCDesk-实机验收清单-2026-12-15.md` 保留，`packaging/windows/build-portable.ps1` 会把它打进 portable 包作为包内 DEVICE-ACCEPTANCE.md，`verify-portable-lifecycle.ps1` 硬依赖该文件。
