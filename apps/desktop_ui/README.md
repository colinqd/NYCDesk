# apps/desktop_ui — Flutter 桌面客户端（Win/Linux 主控 + 被控共用一套 Dart）

**状态：BLOCKED（编译/运行）。本机无 Flutter、无 Dart SDK，因此 `flutter pub get`、`flutter build`、`dart analyze` 全部不可执行。**
本阶段只交付 **Dart 源码（含协议生成物）**，不写 `pubspec.yaml`（一旦写入 `flutter pub get` 就会成为假通过的门禁）。

## 目录约定

```
apps/desktop_ui/lib/
  protocol/gen/            # ★ 生成物，禁止手改（protocol/codegen/emit_dart.py 产出）
    messages_gen.dart      # 10 条会话消息 + 7 条信令消息 + enums + MediaHeader
    errors_gen.dart        # ProtocolErrorCode（13 条）
    profiles_gen.dart      # office / cad 两套 profile 参数
```

## 纪律

- 任何帧**不得**经过 Flutter 图像管线：Flutter 只做 UI、控件与文字叠加，视频帧走原生纹理（P1）。
- 消息结构体、错误码、profile 参数**只允许**来自 `lib/protocol/gen/`（生成物）；手写第二份定义 = 违规。
- 条件编译仅限托盘/安装/权限等少量 `Platform.isXxx`；出现超过 ~10 处需评审是否下沉 `native/common`。
- Dart 侧不实现捕获/编码/注入，只通过契约 ①（`MediaEngine` IPC）调用原生。

## 为什么 Dart 生成物不能在本机验证

无 Dart 编译器 → 只能做文本/符号断言（`tools/ci/contract_check.py` 统计 `messageId` 数量与 `ProtocolErrorCode` 条目数）。
**已知风险**：首次 `pub get` 可能出现类型名与 `dart:core` 冲突（例如 `Error`），因此生成器固定使用 `ProtocolErrorCode`、
`ProfileId`、`Platform` 等无冲突命名；该风险在 P1 首次编译时用 `dart analyze` 收口。
