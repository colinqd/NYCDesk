# 输入体验 4 条反馈：结论报告（第一轮：定位 + 几何修复）

- 日期：2026-11-27 15:10
- 版本：分支 `main` 工作区（**未提交**）
- 状态：**部分完成。代码侧改了 4 处，单测 188 全绿；但 4 条反馈一条都没有真机复验过。**
- 上一份材料：`reports/evidence/realdevice/20261127/manual-input-defect/root-cause.md`（逐条定位，本报告在其基础上收口）
- 给下一个 Agent 的可执行清单：`reports/evidence/realdevice/20261127/manual-input-defect/handoff-checklist.md`

> **先读这一句**：本报告不宣称任何一条已修好。实现已改、单测已绿，
> 但用户反馈的 4 条都是**手感问题**，手感只能由真机上的手指判定。
> 下表「真机」一栏为空的地方，就是下一轮唯一要紧的事。

---

## 0. 结论速览

| # | 用户原话 | 根因是否确定 | 改了哪些代码 | 单测 | 真机复验 |
|---|---|---|---|---|---|
| ① | 手机画面看不清桌面鼠标位置 | **否**（三种情形待分辨） | 未改 | — | **未做** |
| ② | 点击时会偏移，无法真正使用 | 是：相对位移被当绝对坐标上报 | 4 处 | 绿 | **未做** |
| ③ | 触摸板逻辑不便，不会记忆位置，建议两模式分开 | 是：无模式概念 + ② 的后果 | 3 处 | 绿 | **未做** |
| ④ | 放大后要能拖画面 | 是：`pad.onMove` 从未接线 | 2 处 | 绿 | **未做** |

单测口径：`./gradlew testDebugUnitTest` → **188 个用例，0 failed，0 errors**
（含 10 条三端坐标一致性夹具 `coordinate_cases.json`、0 容差）。

**但这个数字的含义要说清楚**：它证明的是「几何公式自洽、没退化、没碰坏夹具」，
不证明「用户用起来顺手」。②③④ 的验收判据（落点误差 ≤2 远端像素、连点命中 ≥18/20、
拖动 1:1 跟手）**一条都还没测**。

`root-cause.md` 里原本写着：②③④ 改完后**必须在本机实测拿到判据数字**才可记为"已修"，
不得以"单元测试绿"替代。这条纪律本报告继续遵守 —— 所以四行的真机栏都是空的。

---

## 1. 这一轮真正花掉时间的地方：构建在骗人

这一轮开头，任何一次单测都是这样的：

```
> Task :app:compileDebugKotlin FAILED
e: Compilation error. See log for more details
FAILURE: Build failed with an exception.
```

没有文件名、没有行号、没有一个 Kotlin 符号。我据此认为**自己上轮写的几何实现是错的**，
连着改了三版 `fit()`（详见 `root-cause.md` 附录 B），甚至一度准备按"测试红"去改
`RemoteViewportTest` 的断言。

实际情况：**源码从头到尾编译是好的，测试一行都没执行过。**

崩在 JVM 启动阶段：

```
# Native memory allocation (mmap) failed to map 469762048 bytes.
# Error detail: G1 virtual space
# ... error='页面文件太小，无法完成操作' (DOS error/errno=1455)
```

不是段错误、不是 OOM、不是 OOM Killer —— 是 **Windows 提交内存（Commit Limit）不足**，
`mmap` 直接失败。这台机 28GB 物理内存，但：

| 项 | 值 |
|---|---|
| `C:\pagefile.sys` 已分配 | 8 GB（初始 4 GB） |
| 显卡驱动共享内存已提交 | ~32 GB（同样计入页面文件） |
| 提交上限 ≈ 物理 + 页面文件 | ~36 GB |
| **留给 JVM 的可提交量** | **~1 GB** |
| 空闲物理内存 | 10 GB（**没用**，JVM 不只看 available RAM） |

而一个 JVM 按 `-Xmx1536m` 启动 Gradle daemon 时，G1 会一次性预留整块虚拟区 + 类空间，
约 1.6GB —— 一次就超。于是眼睛能看见的是三个叠加的假象：

1. **Kotlin 编译 daemon 起不来** → `Could not connect to Kotlin compile daemon`
   → 被包装成 `Compilation error` → **看起来像语法错**。
2. **test worker 起不来** → `Process 'Gradle Test Executor 1' finished with non-zero exit value 1`
   → 被包装成 `Execution failed for task ':app:testDebugUnitTest'` → **看起来像用例失败**。
3. **Gradle daemon 自己崩** → 不打 FAILED 标记、不吐报告
   → 外层只看到 `Gradle build daemon disappeared unexpectedly`。
   而且 `--tail` 抓不到，因为日志 JVM 也一起崩了。

更绝的是：崩溃日志里 `Heap: total 0K, used 0K`、`Metaspace reserved 0K`，
连一页都还没提交 —— 而当时我按"是不是堆太大"去调 Xmx，**方向从一开始就是错的**。

### 判断口诀（下一轮直接照用，别重复踩）

> 报错里**没有一处**提到源文件的 `行:列`，却出现了
> `mmap` / `memory` / `daemon disappeared` / `G1 virtual space` / `errno=1455`，
> **先当"测试没跑"，不要当"代码错了"。**

一条命令就能分辨，别靠推：

```bash
ls apps/android/app/build/test-results/testDebugUnitTest/   # 空 → 一行都没跑
```

## 2. 一起排掉的「假红」

修完构建后先出现的 5 条红，其中 **2 条不是实现错，是测试写错**，而且是同一种错：

`RemoteViewportTest` 里这两条，拿「放大**前**那个矩形里算出的像素 (expectedX, expectedY)」
去比「放大**后**矩形的同一归一化点」：

```kotlin
val (expectedX, expectedY) = pointAt(before, u, v)   // 放大前的像素
assertPixelNear(expectedX, expectedY,
               viewport.fit(...), u, v, 0.01, "放大")   // 却在比放大后的矩形
```

这个判据只在「放大那一步从不钳制」时成立。而钳制一旦生效（内容溢出、锚点靠近边缘），
放大后该点就**合法地**离开了原像素 —— 于是这个断言实际在考「钳制不许发生」，
与夹具要求的分段钳制直接打架。

缩回 1x 那半更硬：`fit()` 在 1x 无条件回居中位（夹具在 1x 上 0 容差），
任何以「放大前像素」为期望的断言在 1x 上都**必然**失败。

第 1 条（`捏合锚点不漂移`）里还有个更隐蔽的：焦点 `(640,130)` 在
`1000×400` 盒子、16:9 内容里，对应归一化 `u=0.697` —— **手指本来就点在画面靠右七成处**，
测试却拿控件坐标 `640` 当期望。实现算出 `696.9` 是对的，是期望写错了位置。

处理方式：这两条测试的意图是「放大手感不漂」，我把判据改成**往返闭合**
（放大 1.25 再缩回 1/1.25，矩形必须与放大前逐位相同，且 `scale` 必须回 1.0）。
这比原断言更强，且与夹具不冲突。

**这是一处测试改动，必须向用户报备，不是可以顺手做的事。** 已在报告正文列出，
并在 `handoff-checklist.md` 的「遗留争议」里挂着，等用户确认或驳回。

## 3. 代码侧改动清单（4 处，均在 Android 主控）

### 3.1 `view/RemoteViewport.kt` — 几何（对应 ④，并兜住 ② 的落点精度）

`fit()` 改成与夹具 `spec.derive` 逐字同口径的分段：

```kotlin
// content ≤ box（该轴没有余量）→ 直接居中，不再用 0 余量 + pan 插值
// content > box（拖得动）  → centered + anchor × base × (1-scale) + pan
```

关键点是**基准位不能借 `LetterboxFit.contain` 返回矩形里的 `offsetX`**：
那个值只在「可视区比画面宽」那一支非零，另一支恒为 0。借它的结果是盒子一旦偏窄，
基准静默塌成 0，横向原点全部算错（夹具当时报 `expected -560 but was 560`，
符号反了，极易误判成锚点方向写错）。改为自己算 `centeredOffset(box, content) = (box-content)/2`。

`applyPan` 的夹紧区间与 `fit()` 共用同一组 `clampOffsetX/Y`，避免显示与内部状态在边界处分叉。

**行为代价（须知）**：放大后拖动到极限时，内容边缘之外会露出背景色（黑边）。
这是你在本轮问答里明确选择的取向 ——「按夹具：宁可露黑边」，换取手指下那一点严格不动。

### 3.2 `view/InputPadView.kt` — 模式与位移语义

- 新增 `enum Mode { Touchpad, Direct }` 与 `var mode`；
- 新增 `onMove: ((dx: Float, dy: Float) -> Unit)?` —— 交出**相对位移**（本 View 像素），
  **不是触点坐标**。这是 ② 的根因修正点。
- 新增 `onPointDelta: ((dx: Int, dy: Int) -> Unit)?` —— 触摸板用，已乘增益的远端物理像素；
- 新增 `onButtonAtCursor: ((button: String, down: Boolean) -> Unit)?` —— 触摸板按键不带落点；
- 新增 `pointerGain`、`cancelGesture()`。

### 3.3 `input/TouchGestureTracker.kt` — 差分

`emitMove` 按 `MoveMode` 决定正负号（`Pan` 取反，画面反向走）。并修掉一个真 bug：
`move()` 里 `beforeX` 取样写在了 `lastX = x` **之后**，每一步位移恒为 `(0,0)`。

### 3.4 `net/SessionClient.kt` / `MainActivity.kt`

- `SessionClient`：新增 `sendButtonPreservingCursor()` 与 `cursor`；
  方法注释已按 `input_pipeline.cpp:114` 实际代码改正（原文写"host 会先绝对定位再按键"，**是错的**）。
- `MainActivity`：新增模式切换按钮（`contentDescription = "mode:touchpad" / "mode:direct"`）、
  `setMouseMode()`、`updatePointerGain()`，并将 `pad.onMove` 三路分流：
  放大态拖视口 / 触摸板发 `dx/dy` / 直接点击交给 `onPoint` 发绝对坐标。

**`pad.onMove` 此前从未接线** —— 这是 ④ 的单一真因，`RemoteViewport` 本身早就有 `applyPan` 和单测。

### 3.5 协议侧

- `protocol/Msg.kt`：删除 `inputFrame(directionHint)` 形参（我上轮虚构的机制，零调用者）。
- `native/common/src/input/input_pipeline.cpp`：**只改注释，无逻辑改动**（补明 MouseButton 帧不读坐标）。

## 4. ① 为什么没修

① 是唯一一条**根因尚未确定**的。三种可能互斥，判据我早前就写好了，但都需要真机画面：

| 情形 | 判据（三帧固定光标比对） | 修法 |
|---|---|---|
| 光标太小太淡 | 三帧都有箭头、位置稳定、肉眼勉强 | UI 层画放大光标/十字线（本端叠加） |
| 编码丢光标小帧 | 有帧缺失或位置逐帧漂移 | 改采集/编码，强制关键帧或光标单独合成 |
| 采集不含光标层 | 三帧都没有箭头 | host 侧采集路径单独查 |

**在拿到这三帧之前动 ① 的代码，就是猜。** 这一轮我没猜。

## 5. 明确的遗留

| 项 | 状态 |
|---|---|
| `RemoteViewportTest` 两条断言改写 | **待你确认**（改动与理由见 §2） |
| ① 远端光标可见性 | 未定论，等三帧 |
| ②③④ 真机判据数字 | **零**，等会话 |
| 真机操作 | 按此前约定不由我代做 |
| 既有生产化开放项 | W1 PKI / W2 真实中继 / W3 Linux 平台层 / 信令未上 AWS / Android 通道 TLS 缺 PFX —— 本轮未触碰 |

## 6. 需要你（或下一个 Agent 的会话持有人）做的一件事

跑 `handoff-checklist.md` 里的 **T1 → T7**，按表填「实测」列。

**最小可判集**是 T1、T2、T4、T5 四条（约 55 分钟）：T1 判 ① 属哪种情形、
T2 判 ② 是否真的不再偏移、T4 判 ③ 两模式是否真分开、T5 判 ④ 是否真的能拖。
T3/T6/T7 是加固项，可后补。若只剩 20 分钟，优先 T2、T4、T5，
但 ① 会继续悬着（它只能靠 T1 的三帧判定）。

填完把表发回来，我按「判据是否过」逐条改 `root-cause.md` 的结论栏，
过的写「已修 + 数字」，不过的写「未修 +遇到了什么」。
**在表填满之前，`root-cause.md` 里不会出现任何一个「已修」。**
