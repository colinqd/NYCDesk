# W4 证据：Android 工程骨架 + 纯 Kotlin 输入映射（2026-11-25）

## 1. 一句话结论

`apps/android/` 最小 Gradle 工程可编译，`./gradlew test` **真跑过并通过**（debug/release 各 8 个用例、0 失败，测试源码 25 条断言），`python tools/ci/boundary_check.py` **PASS（0 违规）**；视频/FFI/信令不在本卡范围，W4.3 记 `BLOCKED-EXTERNAL`（注入方式决策缺失）、W4.4 记 `DEFERRED`（无真机）。

## 2. 交付与任务书对照

| 任务书要求 | 落位 | 状态 / 依据 |
|---|---|---|
| 最小 Gradle 骨架（settings / root build / app build / gradle.properties） | `apps/android/settings.gradle.kts`、`apps/android/build.gradle.kts`、`apps/android/app/build.gradle.kts`、`apps/android/gradle.properties` | 已交付；AGP 8.7.3 + Kotlin 1.9.22（本机 Gradle 缓存已有该组合） |
| `AndroidManifest.xml`，包名 `com.nycdesk.app` | `apps/android/app/src/main/AndroidManifest.xml` | 已交付；`namespace`/`applicationId` 均为 `com.nycdesk.app` |
| `minSdk`/`targetSdk` 取 README 已确认值 | `compileSdk=34`、`minSdk=24`、`targetSdk=34` | **README 未记录这两个值**，按任务书允许的 33/34 取 34；本机已装 `platforms;android-34` + `build-tools;34.0.0`（见 `toolchain.txt`），非猜测 |
| 生成 wrapper | `apps/android/gradlew`、`gradlew.bat`、`gradle/wrapper/{gradle-wrapper.jar,properties}` | `gradle wrapper --gradle-version 8.10.2 --distribution-type all` 成功（`gradle-wrapper.out`）；distributionUrl 为官方 `gradle-8.10.2-all.zip`，本机 `~/.gradle/wrapper/dists` 已缓存该发行版，`gradlew.bat test` 未重复下载 |
| 纯 Kotlin 输入映射（无 Android 依赖） | `apps/android/app/src/main/java/com/nycdesk/app/input/InputMapper.kt` | 绝对坐标 0..1→0..10000（四舍五入 + 夹紧、NaN→0）、`RelativeAccumulator` 亚像素累积后一次性 `drain()`；全文件无 `import android.*` |
| 单测 ≥12 条断言 | `apps/android/app/src/test/java/com/nycdesk/app/input/InputMapperTest.kt` | 8 个用例、**25 条 `assertEquals`**；覆盖 0→0、1→10000、0.5→5000、越界夹紧、负值、相对累积、0.5 舍入边界 |
| W4.3 信令接入/配对 | 未做 | `BLOCKED-EXTERNAL`，见第 4 节 |
| W4.4 真机 HIL | 未做 | `DEFERRED`，见第 4 节 |

## 3. 验收原始输出

`gradle-test.out`（`cd apps/android && .\gradlew.bat test --console=plain`）：

```
> Task :app:testDebugUnitTest
> Task :app:compileReleaseUnitTestJavaWithJavac NO-SOURCE
> Task :app:testReleaseUnitTest
> Task :app:test

BUILD SUCCESSFUL in 27s
46 actionable tasks: 41 executed, 5 from cache
```

同一命令经 Git Bash 复跑（`cd apps/android && ./gradlew test --console=plain`，`gradlew-test-bash.out`）：`BUILD SUCCESSFUL in 10s`、`46 actionable tasks: 1 executed, 45 up-to-date`（第二次为增量，非复用失败）。

JUnit XML（原样归档 `junit-testDebugUnitTest.xml` / `junit-testReleaseUnitTest.xml`）：

```
TEST-com.nycdesk.app.input.InputMapperTest.xml: tests=8 failures=0 errors=0 skipped=0
TEST-com.nycdesk.app.input.InputMapperTest.xml: tests=8 failures=0 errors=0 skipped=0
```

`boundary_check.out`：

```
PASS boundary files=26 violations=0 platform_loc={'native/win_media': 6472, 'native/linux_media': 675, 'apps/android/android': 0}
```

`adb-devices.txt`（`adb devices -l`）：

```
List of devices attached
（空）
```

`toolchain.txt` 要点：OpenJDK 21.0.10（`JAVA_HOME` = Android Studio JBR）；`gradle` 不在 PATH，使用本地发行版 Gradle 8.10.2；`ANDROID_HOME` 已设，platforms 含 android-33/34/35/36；`maven.google.com` HTTP **000**（超时），`maven.aliyun.com/repository/google` 与 `repo1.maven.org` 均 **200**。

## 4. 未覆盖与阻塞

**W4.3（信令接入/配对）—— `BLOCKED-EXTERNAL`（决策缺口）**

- 原计划依赖的「D-052」**不存在于本任务所缺的语义**：`coord/decisions.md` 的 D-052 实为《未验证项口径（W1 期间）》，原文：「① TLS **1.2-legacy** 仍需 `.92`（Win10 1809）实机，保持 `BLOCKED-EXTERNAL`…；② **R-10（TOFU 未接入）与 R-11（TLS 分片）** 在 **W1.6** 关闭…；③ 禁止用 loopback 结果冒充 1809/**LAN**；④ 全部未覆盖项按 D-037 记 `BLOCKED-EXTERNAL`/`DEFERRED` + 解锁条件」——**与该卡所需的 Android 注入方式决策无关**。
- 缺口有据：`DOC/NYCDesk-状态漂移清单与W1并行排期-2026-11-24.md:68`（D4）：「**W4.3 注入方式决策缺失**：实施方案要求按「D-05x」选定 AccessibilityService / Shizuku / root，但 `decisions.md` 只有 D-047–D-054 … 未定前 W4.3 记 `BLOCKED-DECISION`，不得先写实现」；同文件 `:237`/`:240` 再次把该决策列为 P2 开工条件。
- 缺什么：① 注入方式三选一的正式决策（AccessibilityService / Shizuku / root）及其 API 级别与商店合规结论；② D-051 要求的 W1.5 契约 + W2.1/W2.2 FFI 冻结；③ 真机（与 W4.4 同一阻塞）。
- 解锁条件：lead 在 `coord/decisions.md` 新增并签字该决策；随后才可写 `apps/android/**` 的信令/配对代码。本卡**未**先写实现。

**W4.4（真机 HIL）—— `DEFERRED`**：`adb devices -l` 无设备（`adb-devices.txt`）。解锁：一台开启 USB 调试的 Android 机（minSdk 24+）+ 与主控同网段的信令服务器。

**其他边界**

- `boundary_check` 扫的是 `apps/android/android`（`rules.toml` 的 platform 目录），本卡按任务书采用标准 Gradle `app/` 布局，该键实测 **0 行**。故 PASS 只说明「没有新增违规」，**不**代表新写 Kotlin 已受平台层五条规则覆盖；后续若改为 Flutter 插件布局（`apps/android/android`），需同步确认门禁覆盖。
- 未做（本卡范围外）：视频解码/渲染（MediaCodec）、FFI、APK 打包、Lint。
- 依赖获取：`maven.google.com` 不通，`settings.gradle.kts` 把 `maven.aliyun.com/repository/google` 排在 `google()` 之前；AGP 8.7.3 / Kotlin 1.9.22 / JUnit 4.13.2 命中本机缓存。若在无镜像且无缓存的环境，需 Gradle 8.10.2（wrapper 已固定）+ JDK 17+ + 可访问的 Google Maven 镜像。

## 5. 三条复现命令

```powershell
cd d:\MyProg\NYCDesk\apps\android; .\gradlew.bat test --console=plain
cd d:\MyProg\NYCDesk; python tools/ci/boundary_check.py
cd d:\MyProg\NYCDesk; & "$env:ANDROID_HOME\platform-tools\adb.exe" devices -l; git status --porcelain
```
