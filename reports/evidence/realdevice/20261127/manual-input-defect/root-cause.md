# 人工验收第二轮回执：4 条反馈的代码落点与根因

日期：2026-11-27 10:06
输入：用户在真实 Android 手机 + Windows host 上操作 M1/M2，口头反馈 4 条
证据：`reports/evidence/realdevice/20261127/manual-input-defect/`
（`host-0957.log` 为当轮 host 日志，`phone-now.png` 为手机端屏幕）

本轮**只做定位，不宣称已修复**。每条都给出「代码落点 / 判定 / 证据强度 / 
待实测验证的判据」，修复后再按判据逐条复验。

---

## ① 能控制鼠标，但手机画面看不清桌面的鼠标位置

**代码落点**：`view/InputPadView.kt` 的 `onDraw`

**判定**：真缺陷：缺少"远端光标位置"回显。

**分析**：
- 采集板在 `ACTION_UP` 时把 `lastX/lastY` 置 -1，抬手后本地**什么都不画**；
- 就算画，画的也是**手指位置**，不是远端光标位置（两者在相对模式下毫无关系）；
- 手机端画面区是 `SurfaceView`，远端光标是 Windows 画在它自己帧缓冲里的，
  编码上屏后应该能看到 —— 但用户实际上看不到。

后半句必须先验证，不能猜。可能的情形：
1. 远端光标确实在画面里，只是 30fps + 约 0.5× 缩放 + 光标只有 32×32 物理像素，
   上屏后只剩十几像素、且与桌面文字混在起，肉眼难辨；
2. 光标在画面里但残影严重（编码器丢掉了光标更新的小帧）；
3. 光标根本不在画面里（采集排除了光标层，某些 DWM/GPU 捕获路径会这样）。

**本轮能确定的**：用户看到的是采集板里那个**蓝色小点**，那个点画的是手指位置，
不是远端光标。仅此一点就足以造成"看不清桌面鼠标位置"的观感 —— 它在误导人。

**待实测判据**：
- 手机端放大到 2× 后截图，看画面里是否有一个与桌面光标形状一致的箭头；
- 在程序化会话里让远端光标固定不动（只发一次 move），连续截 3 帧手机画面，
  若箭头位置稳定 → 情形 1（可辨性问题，靠 UI 放大光标/十字线解决）；
  若箭头位置逐帧漂移或某帧缺失 → 情形 2（编码问题）。
- 若三帧都没有箭头 → 情形 3（采集问题，需要 host 侧单独查）。

**结论归属**：未定位完成，**不得**在本轮回执里写成"已修"。

---

## ② 移动光标较准，但点击会偏移

**代码落点**：`view/InputPadView.kt` init 块的 `tracker.onButton`

**判定**：真缺陷：单位错配（相对量被当成绝对量），造成**累积漂移**。

**分析**：
- `TouchGestureTracker.onMove` 在改造前交出的是**触点坐标**（`x, y`，本 View 像素）；
- `InputPadView.normalize()` 把它当成"手指点到了画面里的哪个位置"，
  换算成 0..10000 的归一化坐标；
- `MainActivity` 直接 `sendPoint(NormalizedPoint(x, y))` 发给 host；
- 而协议里 `session.input` 的 `x_norm/y_norm` 语义是**绝对定位**
  （`input_pipeline.cpp:241` 用它调 `MouseAbsolute`）；
  相对位移另有一对字段 `dx/dy`（`input_pipeline.cpp:235` → `MouseRelative`），
  单位是**物理像素**。

于是：手指在采集板上移动 10px → 交出归一化约 ×0.3 的比例 → 远端光标**跳到**
"画面 30% 处"。手指停下来不动，光标也不会停在你希望的位置，它停在
"手指离采集板左边多远"换算出来的位置。手指抬起再落下（先 tap 定位再拖），
基准点换了，光标就再跳一次。

**这解释了用户描述的全部三个现象**：
- "移动较准确"：连续拖动时，方向与相对快慢看起来是对的（虽然量被放大了）；
- "点击会偏移"：抬手瞬间 `tap` 会把光标移到**落点**，而落点是手指最后的位置，
  与用户想点的地方之间差着整段累积误差；
- "不会记忆停止位置"：它**从来不记**位置，每次都是按本次触点绝对算。

**证据强度**：代码层确定（语义与单位均与原注释、`input_pipeline.cpp` 的调用分支对得上）；
尚无 host 侧逐帧日志复核。

**待实测判据**：修复后，连续拖 200px 再点，落点与拖动终点误差 ≤ 2 个远端像素；
再拖回原处，光标应回到原坐标（累计误差不累积）。

---

## ③ 触摸板逻辑不便，不会记忆停止位置，建议鼠标模式与屏幕触摸模式分开

**代码落点**：同 ②，另外 `RemoteViewport.kt` 与手势层没有"模式"概念。

**判定**：真缺陷（需求缺口）+ ② 的放大后果。

**分析**：
- 只有一个模式：单指 = 移动光标，双指 = 滚轮/缩放。
  在 PC 远程桌面场景里这其实就是"触摸板"，但实现成了"相对位移却用绝对坐标上报"，
  等于**触摸板的壳、数位板的芯**，两头都不像；
- 用户要的"鼠标模式 / 屏幕触摸模式分开"是产品正确做法（ToDesk、向日葵、
  Windows 远程桌面都这么分）：
  - **鼠标模式（触摸板）**：手指位移 → 光标位移，远端光标位置由远端维护，
    本端**不需要**知道；点击落在远端当前光标处。适合精确操作；
  - **屏幕模式（直接点击）**：点哪就是哪，本端按画面几何映射成绝对坐标。
    适合点大按钮、拖滚动条。
- 用户说"不会记忆停止位置" = 在触摸板模式里期望"位置由远端保留"，
  而现实现每次都重新用触点绝对定位，所以必然不记忆。

**待实测判据**：两模式都提供后，触摸板模式下连点 20 个 20px 小目标，
命中率应 ≥ 18/20；模式切换按钮状态可在 Android 无障碍树里读到（供 E2E 断言）。

---

## ④ 放大缩小文字清楚，但放大后需要能拖动，双指应保持滚轮

**代码落点**：`view/RemoteViewport.kt`（`fit` / `applyPinch`）、`view/InputPadView.kt`

**判定**：真缺陷：`RemoteViewport` 只有缩放，**没有平移**。

**分析**：
- 类注释本身写着"已知边界：缩放 > 1 时内容矩形大于可视区，本端只能操作**可见的那一部分**——
  双指平移已经分配给滚轮，没有再做「放大后拖动画面」的手势。缩小或复位即恢复全范围"；
- `fit()` 里只有 `offsetX = base.offsetX + anchorU * base.contentWidth * (1 - scale)`，
  锚点在捏合结束那一刻就固定了，没有第二个自由度；
- 所以放大后想看画面其它部分，只能先捏回去、再换一处捏 —— 无法"带着看"。
- 用户建议的分配（ToDesk 一致）是合理的：
  - 单指拖动 = 平移画面（仅在放大态；1.0x 时单指仍是移动光标）；
  - 双指滑动 = 滚轮（保持现状）；
  - 双指捏合 = 缩放（保持现状）。

**待实测判据**：放大到 2× 后单指拖动 100px，画面内容应反向移动 100px（1:1 跟手），
且不论拖多快都不出现"内容比手指少走"的滞后；复位后回到居中。

---

## 本轮结论

| # | 性质 | 根因是否已确定 | 是否已修 |
|---|---|---|---|
| ① | 真缺陷（至少"本地点误导"那一半） | 部分：三种情形待实测分辨 | 否，仅记档 |
| ② | 真缺陷 | 是：相对量按绝对量上报 | 待改，附判据 |
| ③ | 需求缺口 | 是：无模式概念 | 待改，附判据 |
| ④ | 真缺陷 | 是：`RemoteViewport` 无平移自由度 | 待改，附判据 |

纪律：②③④ 改完后**必须在本机实测拿到上表的判据数字**才可记为"已修"，
不得以"单元测试绿"替代。

---

## 附：实施中的三个"自查打脸"记录（2026-11-27 12:40）

写这一节是为了防止后面有人（或我自己）把下面的中间态当成已定论。

### A. `TouchGestureTracker.move()` 的差分起点写反了

改造 `onMove` 语义（触点坐标 → 相对位移）时，`move()` 里成了：

```kotlin
lastX = x
lastY = y
val beforeX = lastX   // 已经是新值
val beforeY = lastY
lastX = x             // 又赋一遍，纯噪声
lastY = y
```

于是 `beforeX == x`，`emitMove(before, x)` 里 `dx = 0`，**每一步位移都是 (0,0)**。
单测 `drag_emitsContinuousMovesAndNoButtons` 的断言里第二个点恰好是 `move(0.0,0.0)`，
一眼看出。教训：改写语义时，`before` 的取样位置必须紧贴 `lastX = x` 之前，
且这类"先存后写"的变量名要能自己说明时序（`beforeX` 的 before 指的是"相对谁"）。

### B. `RemoteViewport.fit()` 的居中基准改了两次，两次都错，最后回到原式

这一处是本轮**最贵的坑**，需原样记档，因为它正是 ④ 的实现难点所在。

**第一版（沿用原式）**：`centered = base.offset + (base.content - 缩放后content) / 2`。
当时记录为「9 条 `RemoteViewportTest` 与 10 条 `CoordinateCasesTest` 全部通过，是可用基线」——
**这条记录是假的，见下方 C 节补记**。

**第二版（错误）**：为了"解释"纵向拖不动，我把 `centered` 改成
`if (widthSlack) base.offsetX else (box - width)/2`。推断是错的：
- `LetterboxFit.contain` **本来就两轴居中**（`(w-cw)/2`、`(h-ch)/2`），不存在"顶边对齐"；
- 我以为 900×620 盒子里受约束的是高（`620/900=0.689 < 0.5625`）→ 错，受约束的是**宽**；
- 改完后 6 条三端一致性用例当场红（`origin.x expected -560 but was 0`），
  且纵向仍然"放大不动"——**症状没消失，只是从 1x 挪到了 2x**。
  原因：缩放后内容比盒子大的那两个轴，`centered` 成了负值，锚点项正负抵消，常数项把画面拉回 0。

**第三版（当时当作"修好了"，实际是假绿）**：
```kotlin
val slackX = ((width - boxWidth) / 2.0).coerceAtLeast(PAN_EPSILON)
```
理由写的是「没余量的轴 `clampPan(pan, slack)` 基本恒等于 `-pan`，锚点项正好抵消，
画面稳定停在 `centered`」。**这个推导本身就是错的**：`slack` 被 `coerceAtLeast` 抬到
`PAN_EPSILON` 之后，`clampPan(pan, slack)` 只夹 pan，不会变成 `-pan`，锚点项根本不会被抵消。
工程上真正发生的是 `applyPinch` 每帧把 `panX/panY` 清零，于是锚点始终无效 ——
「能拖」是 pane 被清空后的副作用，不是这套式子推出来的。

更要紧的是：**它当时根本没跑起来。** `gradle.properties` 里
`org.gradle.jvmargs=-Xmx1536m` 且 `org.gradle.parallel=true`，
Kotlin 编译 daemon 与 test worker 各要一个 JVM，而本机 Windows 提交上限（Commit Limit）
被 32GB 显卡驱动共享内存吃掉后只剩约 1GB 出头，JVM 起不来：

```
# Native memory allocation (mmap) failed to map 469762048 bytes. Error detail: G1 virtual space
```

Gradle 只在主输出露一句 `Compilation error. See log for more details` 或
`Gradle build daemon disappeared unexpectedly`，看上去跟语法错一模一样。
**所以那轮报的「10 红」不是夹具在挑实现错，而是测试一行都没执行。**
我也据此错误地纠正了三轮公式，差一步就按假红去改夹具 ——
而夹具明写「三端都不许改生产代码来迁就测试」。

判据：`app/build/test-results/testDebugUnitTest/` 下有没有对应类的 XML。
没有，就说明一行测试都没跑，任何「红」都不构成对实现的证据。

**第四版（当前，真绿）**：构建修好之后才看清真问题只有两处，都在几何公式本身，
与"夹具过严"无关：

1. **基准位不能借 `contain` 返回矩形里的 `offsetX`**。`LetterboxFit.contain` 的
   offsetX 只在「可视区比画面宽」那一支为非零，另一支恒为 0。我拿它当「居中基准」，
   一旦走到窄盒那一支，基准就静默塌成 0 —— 表现成横向原点全算成 0，夹具报
   `actual_1_1_no_scroll 内容原点 x expected -560 but was 560`（符号一起反了，
   极易误判成锚点方向写错）。正确做法是自己算 `(box - content) / 2`。
2. **`size ≤ box`（该轴没有余量）必须单独成一支、直接取居中**，
   不能「用 0 余量 + pan 去插值」：后者在 pan 非 0 时会让内容在 1x 就偏离居中，
   正是夹具 0 容差在 1x 上抓的那类错。

现行 `fit()` 与 `coordinate_cases.json` 的 `spec.derive` 逐字同口径：
`content ≤ box` → 居中 `(box-content)/2`；`content > box` →
`centered + anchor × base × (1-scale) + pan`，pan 夹在
`±min(anchor·base, (1-anchor)·base)` 内。188 个 Android 单测全绿。

**根因修正（这部分不变，仍成立）**：④ 里原先写的「`RemoteViewport` 没有平移自由度」是**错的**，
`applyPan`/`panX`/`panY`/`clampPan` 这一整套本来就在，且有单测覆盖。
真因是 **`MainActivity.wireEvents()` 里 `pad.onMove` 从未被接线**（`InputPadView` 也没有
对外暴露 `onMove`），拖动位移在 View 层就断了，根本没走到视口。
位移通了之后，纵向拖不动是**第二层**问题，由现行 `fit()` 的分段钳制解决，与"有没有自由度"无关。

教训（第二条比第一条贵）：
1. 一旦开始"为了解释 bug 而改公式"，先回头把**数据是怎么走到这个公式的**查一遍。
   这次如果先查接线，就不会白改两版 `fit()`、也不会误伤三端一致性夹具。
2. **构建红了不等于代码红了。** 报错里只要没有一个字提到源文件的 `行:列`，
   却出现 `mmap` / `memory` / `daemon disappeared`，第一件事是确认测试**到底跑没跑**，
   而不是去改被测代码。这条判断只花一条 `ls app/build/test-results/` 就能做完。

### C. 我在同一轮里虚构了两个机制

- `Msg.direction_hint`：注释写它是"不要移动光标"的标记。查证后它是 `session.grant`
  的**租约授权方向**字段，`input_pipeline.cpp` 根本不读它。已连同 `mouseButtonAtCursor()` 一起删除。
- `Msg.inputFrame(directionHint)` 与 `mouseButtonAtCursor()` / `HINT_NO_MOVE`：
  我当时在 `Msg.kt` 里加了一个 `inputFrame(directionHint=...)` 形参，并写下注释称
  「host 收到 `direction_hint=no-move` 就不会移动光标」，据此让触摸板按键
  走一条"不动光标"的通道。查证后两点全错：
  1. `session.input` 里**确实有** `direction_hint`（`protocol/schema/protocol.toml:262`），
     但语义是**事件生效方向**（`client_to_host` / `host_to_client`），
     `required` 都没设；把它当"不要移动光标"的开关是凭空捏了一个含义。
     `input_pipeline.cpp` 从头到尾不读这个字段。真正 `required = true` 的那处
     （`protocol.toml:335`）属于 `session.grant`，是另一条消息。
  2. 那条通道本来就是通的，不需要任何标记：`input_pipeline.cpp` 的 `MouseButton` 分支
     （`:114-135`）只调 `DeliverPendingMove()` 再 `backend_.MouseButton(...)`，
     **从不读帧里的 x_norm/y_norm**。坐标字段确实是 schema 必填位，但填什么都一样。

  两者已一并删除。`SessionClient.sendButtonPreservingCursor` 保留，只做一件事：
  把"这个坐标只是填充值、不代表意图"写在方法名和注释里，收拾干净这处语义。

两条都是同一类错：**在注释里断言了一个我没验证的机制**，然后按那个断言去写代码。
以后凡是要在注释里写"对端会 / 不会做某事"，先去对端源码里找到那一行并附上行号。
若找不到那一行，就不要把那句话写进注释 —— 更不能据此写代码。

（同一条纪律在本轮又救了一次：`SessionClient` 里"host 会先绝对定位再按键"这句旧注释
与 `input_pipeline.cpp:114` 的实际代码矛盾，已按实际代码改正。）

---
