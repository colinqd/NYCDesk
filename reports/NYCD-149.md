# NYCD-149 主控端画面被拉伸：几何必须等比 letterbox

- 分支：`fix/NYCD-149-video-aspect`（本地提交，未 push、未开 PR）
- 代码提交：`71f22d40`（本报告是它之后的一个单独提交）
- 真机验收：**DEFERRED**（三步验法见 §8）

## 1. 结论

`LetterboxFit.contain` 本身没问题；变形来自**画面的形状取自一个线上字段**：主控端把
`session.viewport_ack` 声明的桌面尺寸当宽高比基准，而解码器解出来的那一帧的像素尺寸
**从来没有参与过形状**。现场被控端把这一对数字填成了主控端自己的渲染区尺寸（908×932），
于是 1216×738 的帧被 contain 进一个 908:932 的矩形 —— 渲染矩形 908×932，宽高比偏差 40.87%。

现在形状只由**解码出来的帧像素**决定（`VideoGeometry` + `RemoteViewport.setFrameSize`），
并在绘制出口用帧宽高比再核一次；两道护栏互相独立，任一条在都不会变形。

## 2. 根因：链路与现场证据

现场读数（用户截图原文）：

```
画面 1216×738 · 缩放 2.1x · 已偏移 · 整帧 908×932 → 908×932 (Normal)
```

拆开看这一行就能定位：

- `画面 1216×738` = 解码器报的**真实帧**（[VideoDecoder.reportOutputFormat](../apps/android/app/src/main/java/com/nycdesk/app/media/VideoDecoder.kt)）；
- `整帧 908×932 → 908×932` = ack 的 `source_*` 与 `out_*` 逐值相同，且 `crop == source`
  （`ViewportAck.describe()` 只有在 `crop_w == source_w` 时才写「整帧」）。**source 与 out 相等
  本身就说明它描述的是「这一帧」而不是「桌面」**：帧高 738，而它声称桌面高 932。

改前的几何链路（`file:line` 均为分支前的 main）：

| 步 | 位置 | 做了什么 |
|---|---|---|
| 1 | `MainActivity.onRemoteVideoSize` | 只在 `source.isFull` 时把帧尺寸交给 `viewport.setRemoteSize` |
| 2 | `MainActivity.onViewportAck` → `viewport.offerFrame(ack.source, ack.sourceWidth, ack.sourceHeight)` | ack 的尺寸进入暂存几何 |
| 3 | `RemoteViewport.commitOfferedFrame()` → `setRemoteSize(desktopW, desktopH)` | **ack 声明的桌面尺寸成为宽高比** |
| 4 | `RemoteViewport.contentLayout` → `LetterboxFit.contain(box, aspectRatio)` | 用这个宽高比做 contain |
| 5 | `MainActivity.applyVideoGeometry` → `FrameLayout.LayoutParams(contentWidth, contentHeight)` | 矩形交给 SurfaceView |

第 5 步是致命的一跳：**SurfaceView 的 buffer 由 SurfaceFlinger 直接拉伸到这一层的大小**，
它不认 buffer 自己的宽高比。所以第 3 步那个数字错了，画面就变形。

被控端为什么报 908×932（host 侧，本卡未改，见 §7）：`ack.source_width = frame_width`
（[host_runner.cpp:2074](../native/common/src/session/host_runner.cpp:2074)），而
`frame_width = width`（[host_runner.cpp:1887](../native/common/src/session/host_runner.cpp:1887)）
取的是**采集后端交付的这一帧**；GPU 几何路（`capture_delivered`，
[host_runner.cpp:1838](../native/common/src/session/host_runner.cpp:1838)）交付的已经是裁剪+缩放后的
输出帧，于是 ack 把「交付尺寸」当成了「桌面尺寸」。

## 3. 回归还是从未正确

**从未正确。** 形状取自线上字段这件事从 ack 落地那天就存在，只是字段换过两次：

- `ff7c4695`（`git log -S "ack.source_width" -- native/common/src/session/host_runner.cpp`）引入 ack；
- NYCD-102（`d4d41562`）之前，`MainActivity` 收到 ack 后调的是
  `viewport.setRemoteSize(ack.outWidth, ack.outHeight)`（`git show d4d41562^:…/MainActivity.kt` 第 4051 行）——
  形状来自 `out_*`。按现场的 ack（out=908×932），那套代码会算出同一个 0.974 的宽高比，
  **症状完全相同**；
- NYCD-102 把 `out_*` 换成 `source_*`，修的是它自己的症状（放大后画面回缩），顺带把「整帧时
  以帧为准」的护栏删掉（改成「只在整帧时采纳 ack 的桌面尺寸」）—— 但形状的依据仍然是**别人的说法**，
  不是解码出来的像素。

所以 NYCD-102 不是「把等比改坏」的那一刀，NYCD-137（`cef144cf`，只动 `clampOffsetX/Y` 的锚点基准）
与 NYCD-142（`bcc12ab0`，只动底栏/面板布局）也都没碰宽高比。

**为什么以前的修法没碰到它**：NYCD-102 修的是「倍数被改写」，NYCD-105 修的是「ack 谎报 `out_*` 时改
倍数」——两条都在问「谁改了 scale」，没有一条问过「这一帧的像素有没有参与形状」。只要没人问这一句，
换哪个字段都一样会错。

> 更正：我在开工时的进度汇报里说「回归是 NYCD-102」，读完 `d4d41562^` 的实际调用点后这句不成立 ——
> 改前同样会变形，只是错源是 `out_*`。按「同一症状第二次出现就停止打补丁」的口径，这次的修法因此
> 不换字段，而是**换事实源**。

## 4. 改了什么

| 文件 | 改动 |
|---|---|
| `apps/android/app/src/main/java/com/nycdesk/app/view/VideoGeometry.kt`（新增） | 纯 Kotlin（零 `android.*`）。`frameAspect` / `isFrameSize` / `desktopAspect(frame, source)` / `fit(frameW, frameH, boxW, boxH, scale, panX, panY)` / `frameRect(content, source, frameW, frameH)` / `aspectDrift` / `desktopWidth` |
| `apps/android/…/view/RemoteViewport.kt:296` | 新增 `setFrameSize`：解码器报的帧像素 = 形状的唯一事实 |
| `apps/android/…/view/RemoteViewport.kt:307` | `applySizeFacts()`：`aspectRatio` = `desktopAspect(帧, source)`；ack 声明的桌面尺寸降级为「帧未知时的兜底 + 读数对照」 |
| `apps/android/…/view/RemoteViewport.kt:347` | `fit()` 出口过 `VideoGeometry.frameRect`：槽位（桌面矩形 × source）与帧宽高比不符时按帧重摆 |
| `apps/android/…/view/RemoteViewport.kt:613` | `resetForNewSession` 一并丢掉帧尺寸（否则重连后第一帧按旧分辨率摆一次） |
| `apps/android/…/MainActivity.kt:4518` | `onRemoteVideoSize` 无条件喂帧像素（改前只在整帧时喂） |
| `apps/android/…/MainActivity.kt:5155` | 读数末尾追加 `绘 …` 一段（调纯函数 `renderSummaryText`） |
| `apps/android/…/view/VideoDiagText.kt`（新增函数） | `renderSummaryText(...)`：把「渲染矩形 / 等比与否 / 黑边或裁切 / ack 谎报」拼成一句可读的话 |
| `apps/android/app/src/test/java/…/view/VideoGeometryTest.kt`（新增） | 16 条用例 |
| `tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json`、`reports/stage-b-metrics.md` | 按规程刷新 dup 棘轮基线（`--update-baseline` + `rules_guard.py --update-lock --why`） |

没有加任何「保持比例」开关：默认就是等比。桌面端已有的「铺满」是另一个枚举值
（`SessionZoomMode.fill`，cover 裁切），与本卡无关，也没有被引入 Android。

## 5. 先红后绿

### 5.1 改前就是红的（旧实现，真断言失败，不是编译错）

在 `main` 的几何实现上跑同一组断言：

```
VideoAspectTest > 现场复现：ack 把桌面说成 908x932，1216x738 的帧不许被拉开 FAILED
    AssertionError: 高度必须是 908 × 738/1216 expected:<551.0723684210526> but was:<932.0>

VideoAspectTest > 现场复现 2_11x：放大之后仍按帧的宽高比，画面只许等比缩放 FAILED
    AssertionError: 放大到 2.11x 之后必须仍是 16:9 expected:<0.0> but was:<0.4087206347413599>
```

`932.0` 就是现场那个渲染矩形；`0.4087` 就是「横向压了 40.9%」。

### 5.2 每条新断言怎么让它红（变异检验，逐字节还原）

| 变异 | 打回成什么 | 红的用例 |
|---|---|---|
| **M1** | `frameRect` 出口不核宽高比（槽位什么样就画什么样） | `frameRect 出口：槽位与帧的宽高比不符时按帧重摆` |
| **M2** | 形状只认 ack 声明的桌面尺寸（`applySizeFacts` 忽略帧） | `ack 把桌面说成渲染区尺寸时，生产链路给的就是纯函数的矩形`、`裁剪帧回来之后：槽位按帧收敛…`、`帧尺寸未知时才信 ack…帧一到立刻失效` |
| **M3** | 「放得下的一轴恒居中」改成钉在左上角 | `1216x738…908x551`、`缩放 2_1x…`、`面板被拖高、拖矮…`、`退化输入…`、`ack 把桌面说成渲染区尺寸…`（5 条） |
| **M4** | 读数里写渲染区尺寸而不是渲染矩形（正是现场读数的错法） | `读数写明渲染矩形与等比…`、`读数在放大态说裁切…`（2 条） |
| **M1+M2** | 两条修复同时打回（= 改前两条口径） | 7 条，含 `帧尺寸中途变化（被控端换分辨率）：几何立即按新帧重算`、两条「现场复现」 |

每次变异跑完都用 `cmp` 与备份逐字节比对，输出 `identical`。

顺带记一条不算意外的结论：M2 单独打回时「现场复现」仍绿 —— 因为出口的 `frameRect` 是第二道独立护栏。
两道都在承重：一道管基准（`desktopAspect`），一道管出口（`frameRect`）。

## 6. 渲染尺寸表（本实现的实测值）

计算式：`s = min(视口宽/帧宽, 视口高/帧高)`，`矩形 = 帧 × s × 倍率`，居中（溢出时按平移夹取）。
「比值」= 渲染宽高比 ÷ 帧宽高比，`1.000000000` 即等比。

| 帧 | 视口 | 倍率 | 渲染矩形 (px) | 左上角 | 比值 |
|---|---|---|---|---|---|
| 1216×738（现场帧） | 908×932 | 1x | 908.00×551.07 | (0.00, 190.46) | 1.000000000 |
| 1216×738 | 908×932 | 2.11x | 1915.88×1162.76 | (−503.94, −115.38) | 1.000000000 |
| 1920×1080 | 1080×2400（竖屏整块） | 1x | 1080.00×607.50 | (0.00, 896.25) | 1.000000000 |
| 1920×1080 | 2400×1080（横屏整块） | 1x | 1920.00×1080.00 | (240.00, 0.00) | 1.000000000 |
| 1920×1080 | 2400×800（超宽） | 1x | 1422.22×800.00 | (488.89, 0.00) | 1.000000000 |
| 1280×1024（5:4） | 908×932 | 1x | 908.00×726.40 | (0.00, 102.80) | 1.000000000 |
| 2560×1080（21:9） | 908×932 | 1x | 908.00×383.06 | (0.00, 274.47) | 1.000000000 |

面板连续拖动（908×300 → 908×1400，步长 7px）与 4 种帧 × 3 种视口 × 5 档倍率（0.5–4.0）的
笛卡尔积都在 `VideoGeometryTest` 里逐点断言，容差是编码端偶数对齐的 0.3%（`ASPECT_TOLERANCE`）。

## 7. 桌面端核对（`apps/desktop_ui`）

桌面端与 Android 共用同一套 contain 口径，而且**结构上就不可能变形**：
`SessionViewGeometry.compute` 的基准比例是 `min(vw/remote.w, vh/remote.h)`
（[letterbox_fit.dart:334](../apps/desktop_ui/lib/src/session/letterbox_fit.dart:334)），
`remoteSize` 来自真实画面尺寸；「铺满」是独立枚举 `SessionZoomMode.fill`，注释写明
「用 cover 裁切而不是拉伸」（[letterbox_fit.dart:246](../apps/desktop_ui/lib/src/session/letterbox_fit.dart:246)），
正好是任务书要求的「另一种模式且必须明确标注」。

验证（都在 worktree 里跑，不在主工作区）：

```
cd apps/desktop_ui
flutter analyze                                  → No issues found! (ran in 31.9s)
flutter test -j 1                                → 628 通过 / 2 跳过 / 0 失败，All tests passed!
flutter test -j 1 test/session_view_geometry_test.dart test/letterbox_fit_test.dart
                                                 → 35 通过 / 0 失败（按名字确认）
```

其中按名字确认到 `适应窗口 = contain：整幅放进视口，上下留黑边`、
`铺满 = cover：盖住视口、裁掉溢出，仍是等比`、`适应窗口下换分辨率：黑边按新比例重算，落点立即正确`
（`-v` 输出里逐条出现，不是只看 `All tests passed`）。桌面端未改任何代码。

## 8. 验证命令与结果

| 项 | 命令 | 结果 |
|---|---|---|
| Android 基线（改前） | `./gradlew :app:testDebugUnitTest --rerun-tasks` | 783 通过 / 0 失败 / 2 跳过 |
| Android 改后 | 同上 | **799 通过 / 0 失败 / 2 跳过**（+16 条新用例） |
| 协议 | `python protocol/codegen/gen.py --check` | 12 文件 up to date（schema_rev=22, messages=49, errors=31） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS**：dup / boundary / common_sync / contract / scancode / secret / trustpin / authgate / metrics / rules_guard |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED** |
| dup | `python tools/ci/dupcheck.py --json` | `dup=16700 cap=16926 headroom=226 status=pass`，ratchet digest 已刷新 |
| Flutter | 见 §7 | analyze 干净；628 / 2 跳过 |

本卡没有改 C++/Go，所以没有跑 MSVC/MinGW/Go 那几项（没有可编译的改动；`runall.py` 也不编译它们）。

## 9. 没做到的部分：host 的 `ack.source_*`（需要拍板）

`native/common/src/session/host_runner.cpp` 把**交付帧尺寸**当桌面尺寸回给主控端
（`:1887` `frame_width = width` + `:2074` `ack.source_width = frame_width`）。
主控端现在不会再因此变形（形状只认帧像素），但这台被控端仍会在两件事上说错话：

1. 裁剪帧被报成「整帧」（`crop == source`），面板上的 `reason` 也跟着错；
2. 裁剪帧的 `source` 归一矩形是按错的桌面尺寸除出来的 —— **落点会偏**（形状对、位置错）。

正确的修法只有一行级别：`ack.source_*` 用 `capture_source_width/height`（采集到的桌面像素），
不用 `frame_width/frame_height`。但那是另一个线程负责的文件，按 CREW 我没有动它，等你拍板是否单开一条。

判断方法（现场就能看出来）：修好的读数里若仍然出现 `· ack桌面 908×932 ≠ 1216`，就是这台被控端在说谎；
画面此时**不会**变形（`绘` 那一段仍是等比），但 `整帧` 这个结论是假的。

## 10. 真机验收：DEFERRED（三步验法）

没碰任何手机，也没装包。用户自己点，三步：

1. **重连**：同一地址重连，等首帧上屏，读读数。期望形如
   `画面 1216×738 · 缩放 1.0x · 整帧 … · 绘 908×551 等比 上下黑边`
   ——判据是 `绘` 的宽高比等于 `画面` 的宽高比，且出现 `上下黑边`（不是铺满）。
2. **放大到 2.1x**：矩形变成等比放大（如 `绘 1916×1163 等比 裁切`），**不许**出现 `非等比`；
   缩回 1x 回到 `908×551`。
3. **旋转屏幕**：竖→横→竖各一次，重复第 1、2 步；顺带把面板拖高、拖矮各一次，读数仍须等比。

读数里出现 `非等比 x.xx%` = 本卡的护栏被绕过了（结构上不该发生），请把整行发回来；
出现 `ack桌面 … ≠ …` = §9 的 host 缺陷，画面形状不受影响。
