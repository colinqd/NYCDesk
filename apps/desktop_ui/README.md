# apps/desktop_ui — Flutter 桌面客户端（Win/Linux 主控 + 被控共用一套 Dart）

**状态：P2-A 静态页阶段（2026-11-24）。** Flutter 3.29.3 / Dart 3.7.2 位于 `D:\flutter`。
已用正式应用壳替换计数器模板：连接/配对页 + 会话只读展示壳 + 可注入配对网关。

- **能做什么**：表单校验（host/port/6 位配对码）、错误码文案（来自生成物 `ProtocolErrorCode`）、超时/重试/取消、成功后进入会话壳、断开返回。
- **不能做什么**：不建立真实网络/TLS/pin 连接，无视频纹理、无输入采集、无托盘。默认网关显式返回「原生配对后端未接入」；「界面预览（模拟）」只显示模拟数据并带横幅标注。
- 完整业务 UI 必须等 **W1.5 viewer 契约 + W2.1/W2.2 FFI 冻结**（D-051）后再接。

```powershell
cd apps/desktop_ui
flutter analyze
flutter test
flutter build windows --debug
# 产物：build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe
```

## 目录约定

```
apps/desktop_ui/lib/
  main.dart                # 应用壳 + 主题（深色 Material 3）
  src/pairing/
    pairing_gateway.dart   # PairingGateway / 结果类型 / 未接入与预览实现
    pairing_error_text.dart# wire 错误码 -> 文案（取生成物）
    pairing_controller.dart# UI 交互状态（校验/超时/取消/重试）
    pairing_page.dart      # 连接与配对页
  src/session/
    session_shell_page.dart# 会话只读壳（元信息/统计占位/视频占位）
  protocol/gen/            # ★ 生成物，禁止手改（protocol/codegen/emit_dart.py 产出）
    messages_gen.dart      # 11 条会话消息 + 12 条信令消息 + enums + MediaHeader
    errors_gen.dart        # ProtocolErrorCode（17 条）
    profiles_gen.dart      # office / cad 两套 profile 参数
```

## 纪律

- 任何帧**不得**经过 Flutter 图像管线：Flutter 只做 UI、控件与文字叠加，视频帧走原生纹理（P1）。
- 消息结构体、错误码、profile 参数**只允许**来自 `lib/protocol/gen/`（生成物）；手写第二份定义 = 违规。
- Dart 侧不实现捕获/编码/注入，也不复制 native 会话状态机（`PairingPhase` 仅表示表单交互状态）。
- 静态阶段禁止引入 `dart:ffi` / `DynamicLibrary` / `Texture` / `WebSocket` / `ImageProvider`；接线时一次性替换 `PairingGateway`。

## 已验证与边界

- 已验证：`flutter analyze` 零问题；`flutter test` 6/6（空输入、错误配对码、超时重试、成功进入会话壳、取消后迟到成功不跳页、默认网关冒烟）；Windows Debug 构建通过。
- 未验证：Android 构建（`maven.google.com` 超时需镜像）；Linux 构建（P2-D）；真实连接与原生纹理（W1.5/W2.1/W2.2）。
- 生成物必须由 `python protocol/codegen/gen.py` 产出；手改 `lib/protocol/gen/` 会被 `gen --check` 拒绝。
