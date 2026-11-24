# P2-A Flutter 业务 UI（静态页阶段）—— 验收证据（2026-11-24）

基线 HEAD `b00ade4`；本批改动**未提交**。

## 1. 一句话结论

`apps/desktop_ui` 已从计数器模板替换为正式应用壳：连接/配对页（校验/错误码文案/超时/重试/取消）+ 会话只读展示壳，配对通过注入式 `PairingGateway` 隔离；`flutter analyze` 0、`flutter test` 6/6、Windows Debug 构建通过，门禁 5/5 不回归。按 D-051 未引入 FFI/纹理/真实连接。

## 2. 交付与计划对照

| 计划项 | 交付 | 结果 |
|---|---|---|
| 应用壳 | `lib/main.dart`：`NycDeskApp` 深色 Material 3，首页 `PairingPage` | ✅ |
| 网关契约 | `lib/src/pairing/pairing_gateway.dart`：`PairingGateway`/`PairingRequest`/`SessionSummary`/`sealed PairingResult`；`NativeUnavailablePairingGateway` 显式失败；`DemoPairingGateway` 仅预览 | ✅ |
| 错误文案 | `lib/src/pairing/pairing_error_text.dart`：`ProtocolErrorCode.parse` 生成物映射，仅 `NATIVE_BACKEND_UNAVAILABLE` 手写 | ✅ |
| UI 交互状态 | `lib/src/pairing/pairing_controller.dart`：`PairingPhase{idle,connecting,error,timeout,connected}`（非 native 状态机）、三字段校验、超时、代数失效 | ✅ |
| 连接/配对页 | `lib/src/pairing/pairing_page.dart`：host/port/6 位数字码、三处校验、错误/超时/重试/取消、预览入口、设备与安全信息卡 | ✅ |
| 会话壳 | `lib/src/session/session_shell_page.dart`：元信息、统计占位、视频占位「待 W2.1/W2.4 原生纹理」、断开返回；模拟数据横幅 | ✅ |
| 测试 | `test/pairing_page_test.dart` 5 例 + `test/widget_test.dart` 冒烟；替换计数器测试 | ✅ 6/6 |

**契约清单（Dart 侧）**

- `PairingGateway.pair(PairingRequest) -> Future<PairingResult>`；结果：`PairingSuccess(SessionSummary)` / `PairingFailure(wire)` / `PairingTimeout` / `PairingCancelled`。
- `SessionSummary{host,port,deviceName,tlsVersion,pinStatus,simulated}`。
- `PairingController`：`updateHost/updatePort/updateCode`、`submit/preview/retry/cancel/disconnect`、静态 `validateHost/validatePort/validateCode`、`gateway`/`timeout`（默认 15s）。
- 关键 key：`pairingHostField`/`pairingPortField`/`pairingCodeField`/`pairingSubmitButton`/`pairingCancelButton`/`pairingRetryButton`/`pairingErrorText`/`pairingProgress`/`pairingPreviewButton`/`pairingStaticInfo`/`sessionShellPage`/`sessionMetaCard`/`videoPlaceholder`/`sessionStatsPlaceholder`/`sessionDisconnectButton`/`sessionSimulatedBanner`。

**改动文件**：`apps/desktop_ui/lib/main.dart`（重写）、`lib/src/pairing/*`（4 个新文件）、`lib/src/session/session_shell_page.dart`（新）、`test/widget_test.dart`（重写）、`test/pairing_page_test.dart`（新）；文档 `apps/desktop_ui/README.md`、`README.md`、`DOC/STATUS.md`、`coord/status.md` §39。未改 `lib/protocol/gen/**`、`protocol/**`、native、其他平台目录。

## 3. 验收原始输出

| 命令 | 结果 | 原始日志 |
|---|---|---|
| `cd apps/desktop_ui; flutter analyze` | `No issues found!` | [analyze.log](analyze.log) |
| `flutter test` | `00:01 +6: All tests passed!` | [test.log](test.log) |
| `flutter build windows --debug` | `√ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe`，`FINAL_EXIT=0` | [build-windows.log](build-windows.log) |
| `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=3, messages=23, errors=17)` | [gen-check.log](gen-check.log) |
| `python tools/ci/dupcheck.py` | `PASS dup ratio=1.5083% (dup 3786/251016 tokens, threshold 3.00%, abs 3786/4000 headroom=214)` | [dupcheck.log](dupcheck.log) |
| `python tools/ci/runall.py` | boundary 0 violations、contract 28、secret 0、metrics `reuse=0.8349`、dup PASS | [runall.log](runall.log) |
| `grep -E 'dart:ffi|DynamicLibrary|Texture\(|WebSocket|ImageProvider' apps/desktop_ui/lib` | 0 命中（D-051 边界） | — |

## 4. 未覆盖与阻塞

- **无真实连接**：默认网关固定返回 `NATIVE_BACKEND_UNAVAILABLE`；`PairingSuccess` 仅出现在测试与「界面预览（模拟）」路径，且预览带橙色横幅与 `simulated=true`。真实 SRP/TLS 对接待 W1.5 + W2.1/W2.2。
- **无 FFI/纹理/输入/托盘**：视频区为占位；`Session` 状态机的 native 侧映射未接线（P2-A3）。
- **未构建 Android/Linux**：Android 需镜像（`maven.google.com` 超时）；Linux 属 P2-D。
- **dup 余量仅 214 tokens（3786/4000）**：后续新增 UI 代码必须先跑 `dupcheck.py`，禁止复制粘贴大块控件结构；阈值不得调整。
- 单测中的「超时」由假网关直接返回 `PairingTimeout` 验证，未真实等待 15s；`Future.timeout` 路径由控制器代码覆盖（同一分支）。

## 5. 三条复现命令

```powershell
# 1) UI 静态检查与测试
cd apps\desktop_ui
flutter analyze
flutter test

# 2) Windows Debug 构建
flutter build windows --debug

# 3) 仓库门禁
cd ..\..
python protocol\codegen\gen.py --check
python tools\ci\dupcheck.py
python tools\ci\runall.py
```
