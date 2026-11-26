---
status: current
as_of: 2026-11-24
owner: project-maintainer
source: DOC/NYCDesk-全面复核与优化方案-2026-11-24.md
---

# NYCDesk P2 文件级实施任务清单

## 0. P2 范围

P2 的目标是把 P1 Windows CLI 技术基线推进为可供内测的 Windows 桌面产品，并建立持续验证、观测和发布能力。Android 产品、Linux 最小链路、媒体网络增强和服务化分为独立工作线，不能互相假设已完成。

### P2 不做

- 不在没有 WAN 基准前同时实现完整 UDP/FEC/NACK/拥塞控制。
- 不在 FFI ABI 冻结前大量开发 Flutter UI。
- 不把 Android HIL probe 当作产品 APK。
- 不把 Linux README 当作 Linux 实现。
- 不把 5 分钟长稳写成 30 分钟通过。
- 不在外部安全评审前实现特权远程解锁服务。

## 1. 工作线和依赖

```mermaid
flowchart TD
  G1[P1/G1 收口] --> A[P2-A Windows 产品]
  G1 --> B[P2-B CI/观测/稳定性]
  A --> C[P2-F 安装发布]
  B --> C
  G1 --> D[P2-C Android 产品]
  G1 --> E[P2-D Linux 最小链路]
  B --> F[P2-E 媒体网络增强]
  C --> S[P2 服务化与 IPC]
```

## 2. P2-0 前置收口

### P2-0.1 TLS 总超时和分片回归

**目标**：修正 `native/win_media/tls_schannel.cpp` 的总 deadline 语义，同时保留已有 record/pending/plain 缓冲。

**输入**：

- `native/common/include/nycdesk/transport/tls.hpp`
- `native/win_media/tls_schannel.cpp`
- `native/win_media/socket_win.cpp`
- `tests/native/channel_test.cpp`
- `reports/e9-security-review-package.md`

**验收**：

- TLS 1.3、TLS 1.2 legacy 均能建立连接。
- 慢片段读取不会无限延长单次操作。
- header/body 分片、多 record 和 extra 明文不丢失。
- EOF、timeout、IoError 诊断可区分。
- MSVC `/W4 /WX` 通过。

**证据**：`reports/evidence/p2-tls-fragmentation/`。

**进度（2026-11-24）**：总 deadline 与 Timeout/EOF/IoError 诊断已落；假服务器 3/3 + TLS 1.3 回显 PASS，ctest 25/25、MSVC 零告警。缺口：1.2-legacy 需 `.92` 实机，多 record/extra 明文未补专门用例。

### P2-0.2 门禁编码稳定性

**目标**：使 Python 门禁不依赖 Windows 当前代码页。

**文件**：

- `tools/ci/gatelib.py`
- `tools/ci/runall.py`
- `tools/ci/contract_check.py`
- 新增 `tools/test/ci_encoding_test.py`

**验收**：

```powershell
python protocol/codegen/gen.py --check
python tools/ci/runall.py
python tools/ci/runall.py --json
python tools/ci/runall.py --selftest
```

在默认 PowerShell、UTF-8、Git Bash 和模拟 cp936 输出环境均通过。

**进度（2026-11-24）**：`gatelib`/`runall` 已改为 UTF-8 输出与按字节解码；`tools/test/ci_encoding_test.py` 在 default/GBK/UTF-8 三口径 PASS（Git Bash 未单独模拟）。

### P2-0.3 文档状态统一

**目标**：建立当前状态唯一入口，历史报告保留但不得冒充当前状态。

**文件**：

- `README.md`
- `apps/android/README.md`
- `apps/desktop_ui/README.md`
- `native/win_media/README.md`
- `native/linux_media/README.md`
- `protocol/README.md`
- `DOC/plan/P1-implementation-tasks.md`
- `reports/stage-p1-g1-exit.md`
- `coord/status.md`

**验收**：支持矩阵、消息数、P1/P2 边界、E9 状态和 Flutter/Android 状态无互相矛盾的当前表述。

## 3. P2-A Windows 桌面产品

### P2-A1 FFI/原生边界冻结

**目标**：在 UI 开发前冻结 C ABI、生命周期、线程和错误语义。

**交付**：

- `docs/desktop-ffi-v1.md`
- `native/common/include/nycdesk/desktop_ffi.hpp`
- `apps/desktop_ui/lib/native/ffi.dart`
- `tests/native/ffi_compile_check.cpp`

**必须定义**：实例创建/销毁、异步事件、视频纹理、输入、错误、字符串所有权和线程模型。

**验收**：Windows MSVC 编译检查、Dart analyzer、无跨线程悬垂资源。

### P2-A2 Flutter 连接与配对页

**文件范围**：`apps/desktop_ui/lib/`。

**功能**：配对码、设备信息、TLS 版本、pin 状态、连接错误、取消和超时。

**验收**：widget/integration test 覆盖空输入、错误配对码、超时、重试和成功状态。

### P2-A3 会话状态机

**目标状态**：Idle、Discovering、Pairing、Authenticating、Connecting、StartingMedia、Connected、Degraded、Reconnecting、Closing、Closed、Failed。

**规则**：Flutter 不复制 native 会话状态机；所有状态转换可记录、可测试、可取消。

### P2-A4 原生视频纹理

**文件范围**：Windows texture/FFI 实现和 Dart surface。

**验收**：帧不经过 Flutter Image 管线；支持尺寸变化、降级状态、暂停和恢复；60 帧图案 SSIM 不回归。

### P2-A5 输入、失焦和托盘

**验收**：鼠标、键盘、相对模式、窗口失焦 `ReleaseAll`、断网释放按键、关闭窗口无卡键。

## 4. P2-B CI、观测和稳定性

### P2-B1 Windows/Linux CI

**交付**：CI workflow、CMake Presets、测试报告 artifact。

**Windows**：MSVC、CTest、Go、协议生成、六道门禁、Flutter analyze/test/build。

**Linux**：GCC/Clang common、CTest、Go、协议生成和门禁。

**进度（2026-11-24）**：`.github/workflows/ci.yml` + `native/CMakePresets.json` + `native/win_media/CMakePresets.json` 已落，artifact 上传 CTest JUnit 与步骤日志。本机等价复跑（P0.2 终轮）：MinGW/GCC/Clang ctest 各 **29/29**、MSVC preset 从零重建 **54/54** 零告警、`build/win_media` 零告警、两个冒烟（13/13 与 8/8）ALL PASS。**GitHub Actions 未实际执行**（无 remote/runner），首次真实运行待 push 后补证。

### P2-B2 统一结构化日志

**目标**：替代自由文本作为机器接口，保留人读摘要。

**字段**：event、timestamp、role、transport、tls_version、session_id_hash、error_code、capture_level、profile。

**禁止**：pair code、SRP proof、session key、pin、password、verifier 原文。

**进度（2026-11-24）**：`native/common/{include/nycdesk/log/event.hpp,src/log/event.cpp}` 已落；8 个单测全绿；长稳与冒烟判定改为只读 JSON `event` 字段。未覆盖：host 侧无 `session_id_hash`、`tls_version` 只在信令事件、`profile` 为预留字段。证据 `reports/evidence/p2-b2-log/20261124/README.md`。

### P2-B3 指标

**指标**：帧率、码率、RTT、队列深度、丢帧、解码错误、重连、捕获降级、输入应用/拒绝/投递错误。

**验收**：长稳脚本从结构化事件读取数据，不依赖脆弱的自然语言匹配。

**进度（2026-11-24）**：`video.progress`/`video.rx`/`video.tx`/`capture.state`/`input.stats`/`session.done` 已承载全部指标；2 分钟冒烟 3595 帧、p05 29.91、0 错误。未覆盖：视频模式无 RTT。证据 `reports/evidence/p2-b3-metrics/20261124/README.md`。

### P2-B4 故障注入

覆盖 TLS record 分片、慢读写、对端不读、服务重启、网络断开、证书变化、显示器拔出、DPI 变化和前台窗口切换。

**进度（2026-11-24）**：按「不另建测试二进制」收口——已覆盖 3、自动可测 1、部分 2（TLS 记录层、服务重启闭环）、`DEFERRED` 3（显示器拔出、DPI、前台窗口切换，均为真实桌面事件）。记录层用例并入 W1.6b，重启闭环并入 W1.6。证据 `reports/evidence/p2-b4-fault/20261124/README.md`。

### P2-B5 长稳

P2 先建立 30 分钟门，再建立 8 小时夜间门。必须记录 RSS、FPS、丢帧、重连和错误率。不得修改阈值来适配失败数据。

**进度（2026-11-24）**：30 分钟门 **PASS（6/6）**——期望 54000 帧（30 fps × 1800 s），实收 `frames_rx=53622`（99.3%，门槛 90%）、`fps_p05=29.19`、host RSS 2.61%、client RSS 4.35%、解码/组装/重连 0，阈值未改。**8 小时夜间门 `DEFERRED`**（解锁条件：30 分钟门连续通过 + 夜间窗口）。证据 `reports/evidence/p2-b5-longrun/20261124/README.md`。

## 5. P2-C Android 产品

### P2-C1 正式 Android 工程

把探针和产品分开，创建正式 Flutter/Kotlin 工程、签名配置、版本和发布 manifest。

### P2-C2 控制面

实现设备列表、配对、TLS/pin、输入、前后台生命周期、网络切换和错误恢复。

### P2-C3 真机矩阵

至少覆盖 Redmi K40 当前设备、一个较新 Android 设备和一个低内存设备。每轮保存 APK hash、设备信息和日志摘要。

### P2-C4 APK 发布

建立 debug/release 签名、版本升级、卸载清理和回滚测试。

## 6. P2-D Linux 最小链路

### P2-D1 POSIX CLI

完成 Linux CMake、POSIX socket、TLS、SRP、CLI host/client 和协议/输入回声。

### P2-D2 X11 捕获输入

实现 X11/XShm/XComposite、XTest、RandR 和 DPI 数据采集。业务逻辑继续放 common。

### P2-D3 VAAPI

单独验证能力探测、H.264 编码、软件回退和真实 X11 会话。

### P2-D4 Wayland

作为独立后续任务，不与 X11 第一出口绑定。

## 7. P2-E 媒体和网络增强

### P2-E1 UDP 实验

先建立 TCP 与 UDP 的延迟、丢包、抖动和 CPU 基准，再决定是否实现完整 UDP 媒体。

### P2-E2 FEC/NACK

只有 UDP 基准通过后实施，先定义包丢失、重排、重复和恢复指标。

### P2-E3 硬件编码

按平台能力探测实现 NVENC/AMF/QSV/VAAPI；任何 unsupported 能力必须如实返回并回退软件编码。

### P2-E4 Profile 生效验证

验证 office/cad 的码率、关键帧间隔、色度和输入模式确实到达编码器和输入层。

## 8. P2-F 服务化与发布

### P2-F1 生产信令配置

TLS 必选、明文禁用、证书/私钥权限校验、配置 schema 和健康检查。

### P2-F2 Windows 安装

MSI/MSIX、代码签名、卸载、配置迁移、升级和回滚。

### P2-F3 SBOM 与供应链

记录 `bignum_vendor.cpp` 来源、版本、许可证和漏洞状态；CI 生成 SPDX/CycloneDX SBOM。

### P2-F4 服务 IPC 预研落地

先完成威胁模型、ACL、进程身份验证、消息认证和审计，再实现最小服务。服务不能接触视频数据。

### P2-F5 远程解锁

外部安全评审通过前不得实现生产特权链路。完成服务 IPC 后另立集成验收。

## 9. P2 出口

### G2-A Windows 内测

GUI、FFI、视频、输入、重连、pin 生命周期、安装升级、结构化日志和 30 分钟稳定性全部通过。

### G2-B Android 控制端

签名 APK 能完成配对、连接、输入、断网恢复和版本升级。

### G2-C Linux 最小链路

真实 Linux X11 环境通过构建、连接、捕获和输入。

### G2-D 服务与发布

IPC、ACL、代码签名、SBOM、外部安全评审和发布制品闭环。
