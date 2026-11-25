# apps/desktop_ui — Flutter 桌面客户端（Win/Linux 主控 + 被控共用一套 Dart）

**状态：W2.4 FFI 接线阶段（2026-11-25）。** Flutter 3.29.3 / Dart 3.7.2 位于 `D:\flutter`。
连接/配对页 + 会话只读展示壳 + 可注入配对网关；真实网关走 `nycdesk_ffi.dll`。

- **能做什么**：表单校验（host/port/6 位配对码）、错误码文案（来自生成物 `ProtocolErrorCode`）、超时/重试/取消、成功后进入会话壳、断开返回；`FfiPairingGateway` 调既有 `RunClient` 完成握手/配对，并在成功后创建 FFI 纹理，会话页用 `Texture(textureId:)` 挂载。
- **不能做什么**：Flutter 引擎侧 `TextureRegistrar` 注册未接线（纹理 token 已给出但屏幕不会出现远端画面，PARTIAL）；长驻视频流为 DEFERRED；DLL 缺失时显式回退「原生 FFI 未加载」，不伪造成功。
- 详见 `docs/desktop-ffi-v1.md`。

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
  main.dart                # 应用壳 + 主题（深色 Material 3）；main() 加载平台网关
  native/
    ffi.dart               # nycdesk_ffi.h 的 Dart 薄绑定（构造注入 DynamicLibrary）
    desktop_native.dart    # DesktopNative 抽象 + FfiDesktopNative（唯一 DynamicLibrary.open 点）
    ffi_error_map.dart     # FFI 错误码 -> ProtocolErrorCode.wire
  src/pairing/
    pairing_gateway.dart   # PairingGateway / 结果类型 / 未接入与预览实现
    ffi_pairing_gateway.dart # 生产实现：轮询 FFI 会话 + 创建纹理
    pairing_error_text.dart# wire 错误码 -> 文案（取生成物）
    pairing_controller.dart# UI 状态机：idle/connecting/connected/failed
    pairing_page.dart      # 连接与配对页
  src/platform/
    platform_gateway.dart  # 启动时尝试加载 DLL，失败回退未接入网关
  src/session/
    session_shell_page.dart# 会话壳（元信息/统计占位/Texture 视频区）
  protocol/gen/            # ★ 生成物，禁止手改（protocol/codegen/emit_dart.py 产出）
    messages_gen.dart      # 11 条会话消息 + 12 条信令消息 + enums + MediaHeader
    errors_gen.dart        # ProtocolErrorCode（17 条）
    profiles_gen.dart      # office / cad 两套 profile 参数
```

## 纪律

- 任何帧**不得**经过 Flutter 图像管线：Flutter 只做 UI、控件与文字叠加，视频帧走原生纹理（P1）。
- 消息结构体、错误码、profile 参数**只允许**来自 `lib/protocol/gen/`（生成物）；手写第二份定义 = 违规。
- Dart 侧不实现捕获/编码/注入，也不复制 native 会话状态机（`PairingPhase` 仅表示 UI 状态机 idle/connecting/connected/failed）。
- `dart:ffi` 只允许出现在 `lib/native/` 与 `lib/src/platform/`；widget 一律通过注入的 `PairingGateway`/`DesktopNative` 使用，禁止在小部件里 `DynamicLibrary.open`，测试不得加载 DLL。
- 原生会话逻辑复用 `RunHost`/`RunClient`；FFI 层只翻译参数与错误码。

## 已验证与边界

- 已验证（2026-11-25）：`flutter analyze` 零问题；`flutter test` 13/13（空输入、错误配对码、超时重试、成功进入会话壳、FFI 纹理挂载、窗口尺寸变化、取消后迟到成功、FFI 网关/错误映射）；`nycdesk_ffi.dll` 构建零告警且 27 个导出可加载。
- 未验证/PARTIAL：Flutter 引擎侧纹理注册（需要 runner 的 TextureRegistrar + OpenSharedResource1）；长驻视频流/双向会话（既有 runner 无 cancel/常驻模式）；Linux 构建（P2-D）；真实远端画面（DEFERRED）。
- 生成物必须由 `python protocol/codegen/gen.py` 产出；手改 `lib/protocol/gen/` 会被 `gen --check` 拒绝。
