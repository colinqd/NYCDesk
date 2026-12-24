---
status: current
as_of: 2026-12-10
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
python tools/ci/docs_drift.py --selftest # 5 条“必红输入”+ 2 条反向检查
```

## 1. 当前文档

| 文档 | 说什么 | 维护者 | 以哪份代码/文件为准 |
|---|---|---|---|
| [contracts.md](contracts.md) | 五份接口契约索引、层级归属、输入约定、跨端常量真值 | project-maintainer | `protocol/schema/protocol.toml`、`protocol/schema/errors.toml`、`native/ffi/nycdesk_ffi.h` |
| [session-channels.md](session-channels.md) | 一条 TLS 会话上的五个 SendClass、媒体流、光标通道与回退 | project-maintainer | `protocol/schema/protocol.toml`、`native/common/{include/nycdesk/session,src/session}/cursor_channel.*`、`native/common/src/transport/send_queue.cpp` |
| [lan-direct.md](lan-direct.md) | 直连（不经信令）与信令两条建链路径、选路、宿主监听与安全边界 | project-maintainer | `apps/android/app/src/main/java/com/nycdesk/app/net/{DirectLink,CandidateRouting,SessionPath,ConnectProgress}.kt`、`native/common/src/session/host_runner.cpp` |
| [android-direct.md](android-direct.md) | Android 直连的字段、TOFU、失败文案与真机验收步骤 | android | `apps/android/app/src/main/java/com/nycdesk/app/net/Direct*.kt` |
| [ui-ia.md](ui-ia.md) | 三端角色 × 连接方式的信息架构、文案、字段、状态词 | project-maintainer | `apps/android/app/src/main/java/com/nycdesk/app/view/ConnectScreen.kt`、`apps/desktop_ui/lib/src/connect/link_mode.dart` |
| [controlled-mode.md](controlled-mode.md) | 桌面被控端的 GUI 入口、显式授权与单会话 | windows | `apps/desktop_ui/lib/src/controlled/`、`native/common/src/session/host_runner.cpp` |
| [desktop-settings.md](desktop-settings.md) | 桌面设置文件与界面开关逐项生效位置 | windows | `apps/desktop_ui/lib/src/settings/desktop_settings.dart`、`apps/desktop_ui/lib/src/pairing/pairing_page.dart` |
| [desktop-ffi-v1.md](desktop-ffi-v1.md) | 桌面 FFI v1 的导出、事件、错误码与 ABI 版本 | windows | `native/ffi/nycdesk_ffi.h` |
| [display-topology.md](display-topology.md) | 无输出 / 只有间接输出 / 正常三态：现象、启动自证、提示文案与排障分层 | windows | `native/common/include/nycdesk/common/display_topology.hpp`、`native/common/include/nycdesk/common/display_topology_banner.hpp`、`native/host/main.cpp`、`apps/desktop_ui/windows/runner/display_topology_probe.cpp` |
| [../plans/virtual-display.md](../plans/virtual-display.md) | NYCDesk 虚拟显示器（IddCx 间接显示驱动）的选型、签名/安装/回退与验收判据 | windows | `native/common/include/nycdesk/platform/display_topology_win.hpp`、`native/unlock_service/src/install_win.cpp` |
| [host-instance.md](host-instance.md) | 被控端单实例、接管判定与测试档位隔离 | windows | `native/host/main.cpp`、`native/common/src/session/host_runner.cpp` |
| [pin-manifest.md](pin-manifest.md) | pin manifest 的签名、验签、内置多公钥与作废列表 | security | `server/signaling/internal/pinmanifest/`、`pki/manifest.json` |
| [session-identity.md](session-identity.md) | 会话通道 pin 的来源与优先级（schema_rev 15） | security | `protocol/schema/protocol.toml` 的 `signaling.lookup_reply.session_pin`、`native/common/src/session/` |
| [session-control.md](session-control.md) | 锁屏/隐私屏/锁状态与远程解锁消息族 | windows | `protocol/schema/protocol.toml` 的 `session.lock_*`/`session.unlock*`、`native/common/src/session/` |
| [pairing-codes.md](pairing-codes.md) | 配对码的生成、规范化、受理区间与四端同源 | security | `tests/fixtures/paircode_vectors.json`、`apps/android/app/src/main/java/com/nycdesk/app/net/ConnectCode.kt`、`apps/desktop_ui/lib/src/connect/connect_string.dart` |
| [endpoint-config.md](endpoint-config.md) | `endpoint.json` 的字段、校验与三级来源优先级 | project-maintainer | `server/signaling/internal/endpointconfig/`、`apps/desktop_ui/lib/src/endpoint/endpoint_config.dart`、`apps/android/app/src/main/java/com/nycdesk/app/net/EndpointConfig.kt` |
| [remote-audio.md](remote-audio.md) | 远端麦克风消息族、AAC-LC 参数与设备授权 | windows | `protocol/schema/protocol.toml` 的 `session.audio_*`、`native/win_media/` |
| [relay.md](relay.md) | 中继票据、打洞与回落判据 | server | `protocol/schema/protocol.toml` 的 `signaling.relay`/`punch_*`、`native/common/src/net/`、`apps/android/.../net/Relay*.kt` |
| [ingress.md](ingress.md) | muxd 在 8443 上分流信令、会话隧道与中继 | server | `server/ingress/internal/muxd/` |
| [linux-host.md](linux-host.md) | Linux 被控端的依赖、构建与 X11/VAAPI 采集 | linux | `native/linux_media/`、`native/host/` |
| [linux-desktop.md](linux-desktop.md) | Linux 主控端 Flutter 桌面壳与 CPU 上屏 | linux | `apps/desktop_ui/lib/native/`、`native/ffi/` |
| [signaling-deploy-runbook.md](signaling-deploy-runbook.md) | 信令服务器部署、证书、端口与运维命令 | server | `tools/deploy/aws-ubuntu22/`、`server/signaling/` |
| [signaling-pki.md](signaling-pki.md) | 信令证书体系：自签 pin、Let's Encrypt、step-ca | server | `tools/pki/`、`pki/` |
| [cert-rotation.md](cert-rotation.md) | 生产证书轮换与应急 runbook | server | `tools/pki/`、`tools/deploy/` |
| [signaling-upgrade.md](signaling-upgrade.md) | 远程升级清单契约、两侧拒绝原因码与部署 | server | `server/signaling/internal/{upgrademanifest,upgradeapply}/`、`apps/android_server/.../core/UpdateManifest.kt` |
| [release.md](release.md) | 版本、CHANGELOG、tag、出包与 SBOM 流程 | project-maintainer | `VERSION`、`cliff.toml`、`tools/release/`、`packaging/` |
| [ci.md](ci.md) | 远端 CI 的 job/check 名、步骤清单、版本 pin、本地镜像入口与 CodeQL 安全扫描 | project-maintainer | `.github/workflows/ci.yml`、`.github/workflows/codeql.yml`、`tools/ci/steps.json` |
| [release-notes/0.5.4.md](release-notes/0.5.4.md) | 0.5.4 交付要点（用户视角） | project-maintainer | 该版本 tag 的树与 `CHANGELOG.md` |
| [release-notes/0.5.5.md](release-notes/0.5.5.md) | 0.5.5 交付要点（用户视角） | project-maintainer | 该版本 tag 的树与 `CHANGELOG.md` |
| [test-injection-gate.md](test-injection-gate.md) | 为什么测试/工具不许向用户桌面注入输入，以及删掉了哪些入口 | project-maintainer | `native/client/main.cpp`、`tools/test/`、`tests/support/recording_input_backend.hpp` |
| [known-flakes.md](known-flakes.md) | 已知假红清单与处置 | project-maintainer | `reports/` 对应用例 |

## 2. 历史与重定向

| 文档 | 说什么 | 维护者 | 状态 |
|---|---|---|---|
| [archive/service-ipc-preprint-v0.md](archive/service-ipc-preprint-v0.md) | 服务/凭据 IPC 的 v0 预研稿（威胁模型 T-1…T-9） | security | **历史**：阶段 1 已由 `native/unlock_service` 实现；文中“服务不代为注入”等结论与今天相反 |
| [service-ipc-preprint.md](service-ipc-preprint.md) | 指向归档件的重定向页 | project-maintainer | **重定向**：不要在这里加内容 |
| [archive/README.md](archive/README.md) | 归档规则与删除清单 | project-maintainer | 归档索引 |

## 3. 不在 `docs/` 的文档

- `DOC/STATUS.md`：全仓库唯一「当前状态」入口；数字必须带当轮证据。
- 根 `README.md`：稳定事实（工程纪律、四层归属、构建入口），不复制状态。
- `reports/`：批次报告与证据；被报告引用的证据文件不得删除。
- `coord/status.md`、`coord/decisions.md`：只追加批次历史，不自称最新基线。
- `DOC/plan/`、`DOC/NYCDesk-*`：历史计划与复盘；需要引用时标明日期，不当“当前”读。
