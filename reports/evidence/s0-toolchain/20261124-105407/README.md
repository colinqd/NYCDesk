# S0 工具链就绪与桌面空壳（2026-11-24 10:54）

## 1. 结论

Flutter/Dart 与 Android SDK 已可用，Windows 桌面脚手架生成、静态分析、Debug 构建、空壳启动全部通过。
业务界面（连接/视频/输入/托盘）仍未实现，属 S1；Android APK 属 S2。

## 2. 版本与位置

| 组件 | 版本 / 位置 |
|---|---|
| Flutter | 3.29.3（stable, `D:\flutter`，Flutter 自带 Dart 3.7.2） |
| Android SDK | `C:\Users\DHL\AppData\Local\Android\Sdk`（platforms 33–36.1、build-tools 33–37、NDK 26/27） |
| cmdline-tools | 19.0，本次安装到 `…\Sdk\cmdline-tools\latest` |
| JDK | `C:\Program Files\Android\Android Studio\jbr`（17+） |
| Visual Studio | Build Tools 17.x（`flutter doctor` 检出，含 C++ 桌面工作负载） |
| adb | 37.0.0 |

用户级环境变量（本次写入）：
- `ANDROID_HOME` / `ANDROID_SDK_ROOT` → 上述 SDK 路径
- `JAVA_HOME` → Android Studio 自带 JBR
- `Path` 追加 `D:\flutter\bin`、`platform-tools`、`cmdline-tools\latest\bin`

## 3. 执行步骤

1. `sdkmanager --licenses` 接受 12 条许可（原始输出见 `licenses.log`）。
2. `flutter config --no-analytics`。
3. `apps/desktop_ui`：`flutter create --platforms=windows --project-name nycdesk_desktop_ui .`
   （保留现有 `lib/protocol/gen/`；README 未被覆盖）。
4. 修复生成器 lint：`emit_dart.py` / `emit_profiles.py` 的字段注释把类型放进反引号，
   消除 6 条 `unintended_html_in_doc_comment`（`list<string>` 被当成 HTML 标签）。
   `python protocol/codegen/gen.py` 重新产出。
5. dup 门禁：`flutter build` 生成的 `windows/flutter/ephemeral/**` 属于 engine 绑定生成物，
   加入 `tools/ci/rules.toml` 的 `exclude_globs`（阈值 3%/4000 **未改**）；复制率回到 3750/4000。

## 4. 原始输出

| 文件 | 命令 | 结果 |
|---|---|---|
| `flutter_doctor.log` | `flutter doctor -v` | Flutter/VS/Android/设备探测全绿；网络资源探测 `maven.google.com`、`github.com` 超时 |
| `flutter_analyze.log` | `flutter analyze` | **No issues found** |
| `flutter_test.log` | `flutter test` | 1/1 通过 |
| `flutter_build_windows.log` | `flutter build windows --debug` | 通过，产物 `build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe` |
| `smoke_launch.txt` | 启动 exe，等待 6s | `alive_after_6s=True`（随后手动结束） |
| `runall.log` | `python tools/ci/runall.py` | 5/5；dup 3750/4000、secret 0、contract 21、boundary 0 |

## 5. 边界与风险

- **Android 构建未验证**：`maven.google.com` HEAD 超时（`pub.dev`、`storage.googleapis.com` 正常）。
  S2 前需代理或 `aliyun` 镜像，否则 `gradlew` 拉不到 AGP/Kotlin 依赖。
- `flutter doctor` 的网络资源探测把 maven/github 标红，不影响 Windows 构建；不代表工具链不可用。
- 空壳使用模板 `main.dart`，仅证明「能编译能启动」；不含任何 NYCDesk 业务逻辑。
- 本机 Windows 为 11（10.0.26200），1809 兼容性结论仍以 `.92` 实机为准，不因本次安装改变。
