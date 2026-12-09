# NYCD-197 Android 14+ 屏幕录制授权默认整屏捕获

## 根因

Android 14 起，系统把「录什么范围」当成**调用方可以表达**的一件事：`MediaProjectionManager`
有两条入口，一条不带参数、一条带 `MediaProjectionConfig`。不带参数的那条语义是「用户来选」，
于是 SystemUI 渲染带模式选择器的对话框，**默认项是「单个应用」**，主按钮是「下一步」——
点下去直接进应用选择列表（`MediaProjectionPermissionActivity` 的 mode spinner）。

被控端要的是整台手机的屏幕，所以这个默认是错的。NYCD-191 只解决了「授权对话框能不能弹出来、
能不能换成 `MediaProjection`」，没有问「请求的是什么范围」，所以这条一直没被发现。

改前在 Android 16（API 36）模拟机上取到的层级（原样）：

```
com.android.systemui:id/screen_share_mode_options  android.widget.Spinner
    子节点 text="Share one app"          # 单个应用
android:id/button1 = "Next"              # 下一步 → 应用选择列表
```

## 改法

- `apps/android/app/src/main/java/com/nycdesk/app/media/ScreenCaptureConsent.kt`（新）
  `request(manager, sdkInt)` 返回 `Request(intent, scope)`，范围跟着 Intent 一起出来，不许分开传。
  `ConsentPlan` 是判断表（纯 Kotlin，可在 JVM 单测里驱动）：
  - `sdkInt >= 34`：`MediaProjectionConfig.createConfigForDefaultDisplay()` →
    `createScreenCaptureIntent(config)` → `WholeScreen`；
  - 配置建不起来 / 系统不认：退回 `createScreenCaptureIntent()`，范围标 `SystemChoice`；
  - `sdkInt < 34`：原路径，范围 `WholeScreen`（14 以前系统没有「单个应用」这一项）。
- `apps/android/app/src/main/java/com/nycdesk/app/media/CaptureScope.kt`（新）
  `WholeScreen` / `SystemChoice` 两个取值 + `statusText(base, scope)`。
  **为什么只有两个取值**：平台没有任何公开 API 能把授权结果读回来——
  android-34 / 35 / 36 / 36.1 的 `MediaProjection` 只有 `registerCallback` /
  `createVirtualDisplay` / `stop`，`MediaProjectionConfig` 只有两个工厂方法（`javap` 实读，
  见下方「证据」）。所以能如实说的只有「请求的是默认显示器整屏」或「这次由系统对话框决定」。
  编一个「读出来的范围」比不写更糟。
- `apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt`
  - `1845-1857`：`ScreenCaptureConsent.request(manager)` 取 Intent + 范围，异常路径一并清范围；
  - `2369-2370`：`captureScope` 字段（无会话时为 null）；
  - `1908-1910`：状态行 `CaptureScope.statusText("状态：" + HostTexts.status(snapshot), captureScope)`；
  - `1921-1923`：回到 IDLE 时清范围（下一次授权重新记）；
  - `3700`：授权被拒时清范围。

`net/host/**` 一行未动。

## 证据

### 模拟机 nycdesk-test（android-34 vanilla）——这张镜像证明不了差异

改前 / 改后弹的都是同一个老式对话框：

```
'Start recording or casting with NYCDesk?'  android:id/alertTitle
'Cancel' android:id/button3 / 'Start now' android:id/button1
screen_share_mode_options: 不存在
```

这张镜像的 SystemUI 版本早于「部分屏幕共享」（应用选择器是 14 QPR2 / 15+ 才有），
**改前也没有 spinner**。所以在这张镜像上贴「对话框里没有 `screen_share_mode_options`」是空证据：
改前改后都会通过，证明不了任何事。本报告把它记为已知限制，不当作修复证据。

这张镜像上**能**证明的是非空的那半边（同一台机、同一处）：

| | 状态行 |
|---|---|
| 改前 APK（`b033da744a455efc…`） | `状态：等待连接 · 端口 7812` |
| 改后 APK（`aafc516ca145acd4…`） | `状态：等待连接 · 端口 7812 · 捕获范围：整个屏幕` |

授权流程照旧走通：点「Start now」→ 状态进入「等待连接」，端口 7812 监听中。

### android-36（Android 16, google_apis）模拟机——改前/改后对照

同一台模拟机、同一套操作（装包 → 被控端页 → 点「允许被控」）：

**改前**（0.5.0 基线 `D:/CapyData/build/nycdesk-050/nycdesk-android-0.5.0.apk`）：

```
'Share your screen with NYCDesk?'  screen_share_dialog_title
''  com.android.systemui:id/screen_share_mode_options  android.widget.Spinner  clickable=true
'Share one app'   ← spinner 当前值：单个应用
'Cancel' android:id/button2 / 'Next' android:id/button1
```

**改后**（本分支 `app-release.apk`）：

```
'Share your screen with NYCDesk?'  screen_share_dialog_title
''  com.android.systemui:id/screen_share_mode_options  android.widget.Spinner  clickable=true
'Share entire screen'   ← spinner 当前值：整个屏幕
'Cancel' android:id/button2 / 'Share screen' android:id/button1   ← 直接确认，不再有「下一步」
```

点开 spinner 看选项（改后）：

```
'Share entire screen'  android:id/text1
'Share one app'        android:id/text1
'Not supported by the app'  android:id/text2   ← 单应用项被系统禁选
```

点「Share screen」之后状态行：

```
状态：等待连接 · 端口 7812 · 捕获范围：整个屏幕
```

**口径修正（与任务书的判据不完全一致，必须写清）**：Android 16 上 `screen_share_mode_options`
**节点仍然存在**，不是「对话框里没有 spinner」。真实变化是三条：默认值从「单个应用」变成
「整个屏幕」、主按钮从「下一步」变成「Share screen」、下拉里的「单个应用」被系统标成
**Not supported by the app**（不可选）。原因是 `createConfigForDefaultDisplay()` 把请求范围
钉在默认显示器上，SystemUI 于是禁用了单应用项——这是平台行为，不是我们删了能力：
兜底路径（配置建不出来时退回原对话框）里单应用照样可选手，`ConsentPlan` 也照跑。

### 平台没有「读回范围」的 API

```
$ javap -p android/media/projection/MediaProjection.class        # API 34/35/36/36.1 逐版读过
  public void registerCallback(...); public void unregisterCallback(...);
  public android.hardware.display.VirtualDisplay createVirtualDisplay(...); public void stop();
$ javap -p android/media/projection/MediaProjectionConfig.class
  public static MediaProjectionConfig createConfigForDefaultDisplay();
  public static MediaProjectionConfig createConfigForUserChoice();   # 只有工厂，没有 getter
```

## 单测

`cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks`：**1336 / 0 / 3**
（基线 1329 / 0 / 3，新增 7 条：`ScreenCaptureConsentTest` 4 条、`CaptureScopeTest` 3 条）。

两条断言怎么红过（都实跑过，改回去后又变绿）：

1. `ConsentPlan` 的 SDK 闸 `if (sdkInt >= ScreenCaptureConsent.DEFAULT_DISPLAY_SDK)` 改成 `>`：
   `ScreenCaptureConsentTest > api34AsksForTheDefaultDisplayConfig FAILED`、
   `configCreationFailureFallsBackToTheSystemDialog FAILED`（`133 tests completed, 2 failed`）。
2. `WholeScreen("整个屏幕")` 改成 `("全屏")`：
   `CaptureScopeTest > statusLineNamesTheScopeWhenKnown FAILED`（`3 tests completed, 1 failed`）。

「API 34 带 `MediaProjectionConfig`」是靠**同一个配置对象流进 `createScreenCaptureIntent(config)`**
断言的（`assertSame(config, used)`），「API 33 不带」是靠两个假件都设成「一被调用就
`AssertionError`」断言的——不是只断言结果 scope。

## APK

- `versionName = 0.5.1`，`versionCode = 501`（交付给用户的这一版；`aapt2 dump badging` 实读）
- `sha256` 前 16：`14e4cfeaf5aa77c0`
- 说明：功能提交 `ce01c0f0` 上出的那版是 `0.5.0`/`500`（`aafc516ca145acd4`，模拟机对照用的就是它，
  所以本报告里对照表格写的是 0.5.0/500 那枚）；随后按 COL-219 交付口径追加了只有版本号的提交
  `7f02e8d1`（`VERSION` → 0.5.1、`kAppVersion`、`pubspec 0.5.1+501`、状态栏断言改事实）。
  两者代码完全相同，只有版本号不同。
- 构建：worktree 内 `NYCDESK_KEYSTORE_PROPERTIES=D:/CapyData/keys/keystore.properties ./gradlew :app:assembleRelease`
  （`lintVitalRelease` 同轮通过——API 34 的 `MediaProjectionConfig` 用法没有被判 NewApi）
- 路径：`apps/android/app/build/outputs/apk/release/app-release.apk`（worktree 内，未拷到 `D:/CapyData/build/`）

### 版本号提交后的复跑（不跑门禁、不碰模拟机）

- Android 单测：**1336 / 0 / 3**（与功能提交一致，没有变）。
- `flutter analyze`：No issues found；`flutter test -j 1 test/app_shell_test.dart test/theme_tokens_test.dart`：15 passed。
- `apps/android_server` 的 `:app:testDebugUnitTest`：BUILD SUCCESSFUL（服务端 App 的版本也从 `VERSION` 推导，跟着到 0.5.1/501）。

## 分支

- 分支 `nycd197`（从 `f8e08033` 起），head = `7f02e8d1`（版本号）；功能提交 `ce01c0f0`。
- **未 push、未开 PR**（CREW 第 4 条：用户未授权同步 GitHub）。

## 门禁

- `python tools/ci/runall.py`：**10/10 PASS**（dup / boundary / common_sync / contract / scancode /
  secret / trustpin / authgate / metrics / rules_guard）
- `--selftest`：**44/44**
- `python protocol/codegen/gen.py --check`：12 file(s) up to date（schema_rev=25）
- dup：`tokens=21962 / cap=22351（ratio 口径，未抬阈值）/ headroom=389`，
  `input_digest=dd2cfc2f21ce`（`ratchet[stale]`：与基线 `a2a92eb69afc` 不可比，本轮不报警）。
  dup 绝对值与基线一致（新增代码没有复制粘贴），headroom 从 377 升到 389 是因为总 token 变大。
  **未跑 `--update-baseline`**：基线重签按惯例留给合并者。

## 三问

三问：必须=是；客户需要=是；缺了达不到要求=是

## 收尾

- 模拟机 `nycdesk-test`、`nycd197-api36` 都已关机（未卸载任何用户设备上的东西；`.7` 与 `.217` 全程未碰）。
- 对照用的镜像留在 `%LOCALAPPDATA%\Android\Sdk\system-images\android-36\google_apis\x86_64`，
  AVD 名 `nycd197-api36`（约 3 GB）。要重复这次对照可用它；不需要就直接删这两个。
