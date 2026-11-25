# G4A 界面优先批次 · 2026-11-25 证据

> 对应用户 2026-11-25 新指令：① Android 主控界面+功能优先、被控端仅留图标暂不开发；② Win 桌面界面优先、先跑起来再优化内容。
> 基于工作树（HEAD `b04c36f` 之后的新增改动，**未提交**）。真机：Redmi K40 `M2012K10C` / Android 13 (SDK 33) @ `192.168.110.7:5555`。

## 1. 结论

- **Android 主控端界面：达成。** 在 `apps/android` 纯 Kotlin 骨架上新增 `MainActivity` + `InputPadView`，实现连接表单（校验）、会话展示、输入采集板（复用 `InputMapper.kt` 归一化 0..10000）、tab 切换。`assembleDebug` 成功、JVM 单测通过、APK 安装到真机并逐屏验证。
- **Android 被控端：仅留图标。** 独立 tab，置灰相机图标 + "暂未开发（本轮仅保留入口图标）"，零捕获/注入代码，符合指令。
- **Win 桌面版：界面完整且可运行。** `flutter build windows --debug` 成功产出 exe（1,026,560 B）；启动后 Dart VM service 正常监听，证明程序跑起来。内容（纹理上屏/常驻会话/打包 DLL）按指令后置。
- **本轮不记绿**：真机五段 e2e、真实画面/输入闭环仍为后续内容阶段，未在本批次验证。

## 2. 原始输出

| 项 | 命令 | 结果 |
|---|---|---|
| Win 构建 | `cd apps/desktop_ui && flutter build windows --debug` | `√ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe`（22.4 s） |
| Win 启动 | 运行 exe | `flutter: The Dart VM service is listening on http://127.0.0.1:51389/...`（进程存活确认） |
| Android 编译 | `./gradlew :app:assembleDebug --offline` | `BUILD SUCCESSFUL in 15s`；APK 810,721 B |
| Android 单测 | `./gradlew :app:testDebugUnitTest --offline` | `BUILD SUCCESSFUL`，`InputMapperTest` 无回归 |
| APK 打包 | `packaging/android/build-apk.ps1` | `sha256=f868340212bed03e275c9d2548e0c0339aa3ed3d80b009fdc637f312e695435e` |
| 真机安装 | `adb ... install -r app-debug.apk` | `Success` |
| 真机启动 | `adb ... am start -n com.nycdesk.app/.MainActivity` | `topResumedActivity=com.nycdesk.app/.MainActivity`，无 FATAL 崩溃 |
| 输入板交互 | `adb shell input tap` + uiautomator dump | 坐标读数从"未捕获"变为"已释放（ReleaseAll）"，说明 DOWN/UP 回调均触发 |

## 3. 界面截图（真机实测）

| 文件 | 内容 |
|---|---|
| `screens/main_fresh_launch.png` | 冷启动默认连接页：主机/端口/配对码表单 + "连接"/"界面预览（模拟）"按钮 |
| `screens/controlled_tab.png` | 被控端 tab：置灰图标 + "暂未开发（本轮仅保留入口图标）" |
| `screens/session_preview.png` | "界面预览（模拟）"后的会话页：元信息 + 画面占位 + 输入采集板 + 坐标读数 |
| `screens/ui_dump.xml` | uiautomator 层级，证明所有控件 clickable/enabled |

## 4. 阻塞与边界

- **输入注入/真实连接**：本轮界面演示不加载原生库、不发包，"模拟"字样已在界面显式标注，不伪造成功。真实 Input 消息接线属后续内容阶段。
- **真机 e2e (G4A-C)**：未执行，保持后续阶段；本批次不记绿。
- **Flutter Android 壳（D-057）**：未采用，本轮走纯 Kotlin 原生 View；理由见方案文档 §0b。Flutter 壳保留为后续演进选项。
- **Win GUI 截图**：无人值守会话下窗口随会话结束关闭，未留桌面截图；exe 可启动由 Dart VM service 输出 + 进程存活证明。
- **adb daemon**：不跨 Bash 调用存活，所有真机操作在同一命令内先 `connect` 再执行。

## 5. 复现命令

```bash
# Win
cd apps/desktop_ui && flutter build windows --debug
# Android
cd apps/android && ./gradlew :app:assembleDebug --offline && ./gradlew :app:testDebugUnitTest --offline
cd ../.. && powershell -ExecutionPolicy Bypass -File packaging/android/build-apk.ps1
# 真机（单条命令内 connect）
D=192.168.110.7:5555; adb connect $D && adb -s $D install -r packaging/dist/android/app-debug.apk \
  && adb -s $D shell am start -n com.nycdesk.app/.MainActivity \
  && adb -s $D exec-out screencap -p > reports/evidence/g4a/20261125/screens/recheck.png
```
