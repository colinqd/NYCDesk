# apps/desktop_ui — Flutter 桌面客户端（Win/Linux 主控 + 被控共用一套 Dart）

**状态：S0 工具链就绪（2026-11-24）。** Flutter 3.29.3 / Dart 3.7.2 位于 `D:\flutter`，
已生成 Windows 脚手架，`flutter analyze` 零问题，`flutter build windows --debug` 通过，
空壳可启动。**业务界面（连接页/视频纹理/输入/托盘）仍未实现**，属 S1。

```powershell
cd apps/desktop_ui
flutter analyze
flutter build windows --debug
# 产物：build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe
```

## 目录约定

```
apps/desktop_ui/lib/
  protocol/gen/            # ★ 生成物，禁止手改（protocol/codegen/emit_dart.py 产出）
    messages_gen.dart      # 10 条会话消息 + 12 条信令消息 + enums + MediaHeader
    errors_gen.dart        # ProtocolErrorCode（13 条）
    profiles_gen.dart      # office / cad 两套 profile 参数
```

## 纪律

- 任何帧**不得**经过 Flutter 图像管线：Flutter 只做 UI、控件与文字叠加，视频帧走原生纹理（P1）。
- 消息结构体、错误码、profile 参数**只允许**来自 `lib/protocol/gen/`（生成物）；手写第二份定义 = 违规。
- 条件编译仅限托盘/安装/权限等少量 `Platform.isXxx`；出现超过 ~10 处需评审是否下沉 `native/common`。
- Dart 侧不实现捕获/编码/注入，只通过契约 ①（`MediaEngine` IPC）调用原生。

## 已验证与边界

- 已验证：`flutter analyze` 零问题；Windows Debug 构建通过；空壳启动后持续运行 6 秒。
- 未验证：Android 构建（`maven.google.com` 当前超时，S2 前需代理或镜像）；Linux 构建（P2）；业务 UI。
- 生成物必须由 `python protocol/codegen/gen.py` 产出；手改 `lib/protocol/gen/` 会被 `gen --check` 拒绝。
- 首次 `pub get` 的类型名冲突风险已排除：生成器使用 `ProtocolErrorCode` / `ProfileId` / `Platform` 等无冲突命名，`flutter analyze` 已通过。
