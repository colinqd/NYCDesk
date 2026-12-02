# apps/desktop_ui — Flutter 桌面客户端（Win/Linux 主控 + 被控共用一套 Dart）

**Flutter 3.29.3 / Dart 3.7.2（`D:\flutter`）。完成度与测试数字只看 [`DOC/STATUS.md`](../../DOC/STATUS.md)**；
本文件只写这个目录的结构、约定与纪律，不复制状态。

连接/配对页 + 会话页 + 被控页；真实网关走 `nycdesk_ffi.dll`（绑定在 `lib/native/`，
契约见 [`docs/desktop-ffi-v1.md`](../../docs/desktop-ffi-v1.md)）。

```powershell
cd apps/desktop_ui
flutter analyze
flutter test -j 1          # 必须串行：FakeAsync 里的死等会拖成假红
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
    session_shell_page.dart# 会话页（画面 + 控制面板 + 输入转发）
  src/controlled/
    controlled_page.dart   # 被控页（授权、实例盘点、接管/停止）
  protocol/gen/            # ★ 生成物，禁止手改（protocol/codegen/emit_dart.py 产出）
    messages_gen.dart      # 会话/信令消息 + enums + MediaHeader（条数以 protocol/gen/manifest.json 为准）
    errors_gen.dart        # ProtocolErrorCode（条数以 manifest.json 为准）
    profiles_gen.dart      # office / cad 两套 profile 参数
```

上面只列主干。`lib/src/` 下另有 `controlled/`（实例盘点与接管）、`transfer/`（文件互传）、
`camera/`、`settings/`、`shell/`、`tray/`、`trust/`、`endpoint/`，按根 README 的四层归属表落层。

## 纪律

- 任何帧**不得**经过 Flutter 图像管线：Flutter 只做 UI、控件与文字叠加，视频帧走原生纹理（P1）。
- 消息结构体、错误码、profile 参数**只允许**来自 `lib/protocol/gen/`（生成物）；手写第二份定义 = 违规。
- Dart 侧不实现捕获/编码/注入，也不复制 native 会话状态机（`PairingPhase` 仅表示 UI 状态机 idle/connecting/connected/failed）。
- `dart:ffi` 只允许出现在 `lib/native/` 与 `lib/src/platform/`；widget 一律通过注入的 `PairingGateway`/`DesktopNative` 使用，禁止在小部件里 `DynamicLibrary.open`，测试不得加载 DLL。
- 原生会话逻辑复用 `RunHost`/`RunClient`；FFI 层只翻译参数与错误码。

## 已验证与边界

- **数字不在这里**：`flutter analyze` / `flutter test -j 1` / Windows 构建的当前结果与日期看
  [`DOC/STATUS.md`](../../DOC/STATUS.md) §1「Flutter 桌面」与 §2。测试必须串行跑（`-j 1`）：
  `testWidgets` 的测试体在 FakeAsync 里，`Future.delayed` 是死等，一条卡住会把整轮拖成
  `did not complete` 的假红。
- 稳定边界：DLL 缺失时显式回退「原生 FFI 未加载」，不伪造成功；`lib/protocol/gen/` 是生成物，
  手改会被 `gen --check` 拒绝；Linux 桌面构建属未验证项（本机只有 Windows 工具链）。
- 帧不得经过 Flutter 图像管线：视频走原生纹理，Dart 只做 UI 与控件。
