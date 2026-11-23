# apps/android — Flutter 主控 + Kotlin 插件

**状态：BLOCKED（编译/运行）。本机无 Flutter/Dart SDK、无 Android SDK/NDK、无 Gradle，`flutter build apk` 与 `./gradlew` 均不可执行。**
本阶段只记录目录归属与纪律，不生成任何 Kotlin 源文件（避免写出无法编译、也无法被门禁覆盖的代码）。

## 归属

- v1 口径：**Android 仅主控**（不做被控，不做 TURN，仅信令 + STUN）。
- Kotlin 插件只实现 platform 层：`MediaCodec` 解码、`SurfaceView`/`TextureView` 渲染、触摸/键盘注入到 `InputBackend` 等价语义。
- 计划落位（P2）：`apps/android/android/src/main/kotlin/...`，受 `tools/ci/boundary_check.py` 的 platform 规则约束
  （禁平台互引、禁引用 common 业务逻辑头、禁 profile 分支/JSON、LOC ≤ 15000）。
- 信令服务器 Android 形态是**独立 APK**（gomobile AAR + 前台服务），不在本目录，属 `server/signaling` 的交付物。

## 纪律

- 不需要在 App 内再实现一遍协议：直接消费 `server/signaling` 同源生成物或 Dart 侧 `lib/protocol/gen`（跨端一致由 `contract_check.py` 保证）。
- 任何 Android 特有判断（`Build.VERSION`、权限、前台服务通知）限定在本目录，不得下沉污染 `native/common`。
