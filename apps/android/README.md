# apps/android — Flutter 主控 + Kotlin 插件

**状态：W4 骨架（2026-11-25）。** S0（2026-11-24）已装好 Flutter 3.29.3、Android SDK/NDK/cmdline-tools 与 Gradle 所需 JDK，许可证已接受。
W4 卡已落最小 Gradle 工程（标准 `app/` 布局，包名 `com.nycdesk.app`，`compileSdk=34`/`minSdk=24`/`targetSdk=34`）与纯 Kotlin 输入映射
`app/src/main/java/com/nycdesk/app/input/InputMapper.kt` + JVM 单测；仍无 APK、无视频/FFI/信令（W4.3 待注入方式决策），证据见
`reports/evidence/w4/20261125/`。`maven.google.com` 仍超时，`settings.gradle.kts` 已把阿里云 Google 镜像排在最前、`google()` 作回落。

## 归属

- v1 口径：**Android 仅主控**（不做被控，不做 TURN，仅信令 + STUN）。
- Kotlin 插件只实现 platform 层：`MediaCodec` 解码、`SurfaceView`/`TextureView` 渲染、触摸/键盘注入到 `InputBackend` 等价语义。
- 计划落位（P2）：`apps/android/android/src/main/kotlin/...`，受 `tools/ci/boundary_check.py` 的 platform 规则约束
  （禁平台互引、禁引用 common 业务逻辑头、禁 profile 分支/JSON、LOC ≤ 15000）。
  **W4 实测**：本卡按标准 Gradle 布局落在 `apps/android/app/`，`apps/android/android` 目录尚未创建，门禁对该键记 0 行；
  改为 Flutter 插件布局时需重新确认覆盖范围。
- 信令服务器 Android 形态是**独立 APK**（gomobile AAR + 前台服务），不在本目录，属 `server/signaling` 的交付物。

## 纪律

- 不需要在 App 内再实现一遍协议：直接消费 `server/signaling` 同源生成物或 Dart 侧 `lib/protocol/gen`（跨端一致由 `contract_check.py` 保证）。
- 任何 Android 特有判断（`Build.VERSION`、权限、前台服务通知）限定在本目录，不得下沉污染 `native/common`。
