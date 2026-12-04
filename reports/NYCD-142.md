# NYCD-142：Android 主控端界面重建（归类 / 布局 / 视觉语言）

## Outcome

Android 主控端的会话界面按用户的原话「重建归类、布局」重做了一遍：**两条条 + 四块各自记锚点的
浮窗** 换成了 **一个常驻底栏（≤6 槽）+ 一块共用几何的面板区（同一时刻只开一块）**。功能一个没丢，
键盘与文件仍是一级一次点击；控制面板与信息面板合并成一个「详情」抽屉。

- 分支 `feat/android-ui-refresh`，**代码 head `55705f8ac2e79b248ba886f1aeb94d961a04f590`**
  （`bcc12ab0` 布局重建 → `55705f8a` 修掉一处 `as Button` 的运行时崩溃，见 §「提交后自查」）。
  这个 sha 之后还有若干提交，但**只动本文件**（报告更新）；分支总 head 见交付消息。
  从 `main@f58cde79` 切出；未 push、未开 PR、未合并。
- 只动 `apps/android`：`MainActivity.kt`（会话页 UI 层）、`view/UiPalette.kt`、`view/SessionDock.kt`、
  `session/SessionOverlay.kt`、`res/drawable/ic_dock_*.xml`（8 个自绘 vector）、`AndroidManifest.xml`
  一行 `windowSoftInputMode`。协议、宿主、会话/传输逻辑、生成物一律未动（`gen.py --check` 12 文件 up to date）。
- 不迁 Compose、不引任何依赖（图标是自己画的 vector）。

### 改前 → 改后（结构）

| | 改前 | 改后 |
|---|---|---|
| 常驻控件 | 浮动工具条（可拖/可收成胶囊）+ 常驻入口条（可拖） | **一个**底栏：竖屏贴底、横屏贴右侧 |
| 浮窗数量 | 4 块（控制面板 / 信息面板 / 文件面板 / 鼠标面板），各自一个归一化锚点 | 1 块（鼠标面板）。其余四块面板共用**同一块几何**，同一时刻只开一块 |
| 锚点数 | 6（工具条、控制面板、信息面板、文件面板、输入条、鼠标面板） | 1（鼠标面板） |
| 面板能否互相遮挡 | 能（各处独立 `visibility`） | 不能（互斥 reducer，见 `SessionOverlay`） |
| 缩放读数 | 底部左侧一枚浮动胶囊 `1.40x` | 底栏「画面」槽下面的小字（同一枚按钮既是读数也是复位） |
| 断开 | 工具条 → 更多 → 断开（工具条收起时是第 4 次点击） | 底栏「更多」→ 第一行红字「断开连接」+ 二次确认 |

### 归类（底栏 6 槽，顺序固定）

| 槽 | 分组 | 图标 | 点一下发生什么 | 点击数（从「只看画面」） |
|---|---|---|---|---|
| 键盘 | 输入 | `ic_dock_keyboard` | 输入区出现 + 拿焦点 + 弹输入法（一次到「能打字」） | **1** |
| 文件 | 传输 | `ic_dock_file` | 文件面板（发送 / 传输 / 要约） | **1** |
| 鼠标 | 输入 | `ic_dock_mouse` | 浮动鼠标面板（左/中/右锁存 + 滚轮） | **1**（改前 3） |
| 画面 | 显示 | `ic_dock_view` | 整幅适应并居中；小字显示当前倍数 | 1（改前工具条收起时 2） |
| 详情 | 信息 | `ic_dock_detail` | 详情抽屉：目标屏 + 画面/链路/丢弃 + 连接详情 | 1（改前 3） |
| 更多 | 系统 | `ic_dock_more` | 「更多」抽屉（下表） | 1 |

### 「更多」抽屉（分组 + 每行一件事，不再有第二层折叠）

| 分组 | 行 | 改前在哪 | 现在几次点击 |
|---|---|---|---|
| 系统 | **断开连接**（红字 + 红边 + 电源图标 + 二次确认） | 工具条→更多→断开 | 2（改前 3，收起态 4） |
| 显示 | 适应屏幕 / 100% / 放大 / 缩小 | 工具条主条 + 更多 | 2 |
| 显示 | 诊断读数（开/关） | 更多→诊断 | 2（改前 3） |
| 输入 | 旋转方向 / 锁定方向 | 工具条主条 + 更多 | 2（改前 1） |
| 输入 | 按住左键 / 按住中键 | 工具条→更多 | 2（改前 3） |
| 输入 | 指针模式（绝对/触摸板） | 工具条→更多 | 2 |
| 远端 | 锁屏远端 / 隐私屏 / 远程解锁 / 解锁服务 | 工具条→更多 | 2 |
| 设置 | 滚轮灵敏度（读数 + 滑杆） | 工具条→更多 | 2 |
| 信息 | 目标屏芯片 | 控制面板 | 1（在详情里） |
| 信息 | 画面/链路/丢弃读数 + 连接详情块 | 信息面板 / 控制面板 | 1（在详情里） |

**「旋转方向」从 1 次变 2 次**是这一轮唯一的退步，理由：它是「设置」不是「动作」，改前占了主条
三分之一的位置，而用户真正高频的是键盘/文件/鼠标。要放回一级就得挤掉上面六枚之一。

### 视觉语言（`view/UiPalette.kt`，全部有单测）

- 色板一套：面 `#F0161B22`（94%）、前景 `#E6EDF3`、次要 `#8B949E`、强调 `#58A6FF`、危险填充
  `#F85149` / 危险文字 `#FF7B72`、细边框 `20%` 白、凹槽 `#0D1117`；强调填充上的字用深墨 `#0D1117`。
  **每种承载文字的色对对白/黑两种极端背景都 ≥ 4.5:1**（WCAG 1.4.3，判据在 `UiPaletteTest`）。
- 圆角 12dp（面板）/ 8dp（按钮），一切间距是 **4dp** 的整数倍，触摸目标 ≥ **48dp**，细边框 **1dp**。
- 图标为主、文字为辅：槽位 56dp 见方 = 20dp 图标 + 9sp 小字；小字是一两个词，完整说明在
  `contentDescription`（`SessionDock.Slot.description`，逐条非空、单测覆盖）。
- 面板进出 200ms：进入 `DecelerateInterpolator`、退出 `AccelerateInterpolator`，
  `UiPalette.easeOutCubic` 单调且**不过冲**（单测逐点断言，用户明说不要弹跳）。
- 面板位置：竖屏在底栏上方（最多占 55% 高），横屏在底栏左侧（最多占可用宽度 90%）——
  与底栏**几何上不可能重叠**，不是靠摆放顺序凑的。

### 根因（为什么改前会长成这样）

改前的每一块都是「用户报了一个问题 → 加一枚按钮/一块面板」叠出来的：NYCD-126 把键盘从控制面板
搬进常驻条，COL-80/81 给两块面板各一个开关，NYCD-141 又给文件加一块浮窗。每一块都自带
`ToolbarAnchor`、自带可见性、自带「可以在哪一片区域里拖」，**从来没有一个地方决定「屏幕上同时
能有几块东西」**。于是「挡画面」「找不到入口」「面板互相压住」这三个症状反复出现，而每次修法都是
再挪一次位置。这一次的做法是把「同时只能有一块」变成**结构**（`SessionOverlay` 是三块面板 + 鼠标面板
的唯一可见性来源，`SessionDockLayout` 是唯一的几何），不再依赖六个锚点碰巧不重叠。

## 验证

### Android 单测（先红后绿）

基线 `736 / 0 失败 / 2 跳过`。本轮 **756 / 0 失败 / 2 跳过**（72 个测试类）。命令：

```
cd apps/android && ./gradlew --init-script <build-dir.init.gradle.kts> :app:testDebugUnitTest --rerun-tasks
```

（`--init-script` 只把构建输出指到 `D:/CapyData/build/nycd142`，不放主工作区、不挤 C 盘。）

| 变化 | 用例数 |
|---|---|
| 新增 `SessionDockTest`（归类、一级入口、摄像头预留、功能清单、分组排序与危险动作） | +8 |
| 新增 `SessionDockLayoutTest`（竖屏/横屏/四类屏幕的底栏×抽屉不重叠与槽位/触摸目标） | +7 |
| 新增 `UiPaletteTest`（对比度、网格、动效） | +7 |
| 新增 `DockIconsTest`（每个图标都有 vector 文件、有 path、是白色可 tint） | +4 |
| 新增 `SessionOverlayTest`（互斥、一次点击到位、收起、漂移） | +9 |
| 删除 `ResidentBarLayoutTest` / `KeyboardDockLayoutTest` / `PanelVisibilityTest`（被测类已删除，断言并入上面五个） | −15 |
| `FileTransferTextTest` 改一条（入口文案不再带 emoji） | ±0 |

### 新断言逐条的红证据（怎么造的红 / 红了什么 / 随后还原）

三组变异，每次只改实现、不改测试；拿到红之后从备份还原并重跑全绿。

| 变异 | 变红的用例（实测消息） |
|---|---|
| A1 把槽位「文件」与「画面」对调 | `SessionDockTest > 槽位不超过 6 个且顺序固定`：`槽位顺序就是用户的位置记忆… [keyboard, view, mouse, file, detail, more] expected:<[keyboard, file, mouse, view, detail, more]>` |
| A1 同上 | `SessionDockTest > 摄像头入口落地后替换画面槽，槽位仍然是 6 个`：`摄像头入口必须在底栏上` |
| A2 次要前景 `#8B949E` → `#6E7681` | `UiPaletteTest > 前景色在面板底上的两种背景都过 4_5`：`次要前景 压在 白色远端 上的面板底 = 3.22:1，要求 ≥ 4.5` |
| A3 面板不再互斥（键盘开着还能开别的） | `SessionOverlayTest > 互斥——打开一块必然关掉另一块`、`…互相切换来回四次也不会漂`：`expected:<[more]> but was:<[keyboard]>` |
| B1 删掉抽屉里的「旋转方向」一行 | `SessionDockTest > 既有功能一个都不许丢——抽屉里逐项都在`：`expected:<[disconnect, fit, … rotate …]>` |
| B2 把「隐私屏」也标成危险动作 | `SessionDockTest > 抽屉按分组排好序，断开连接单独一行且排在最前面`：`危险动作只能有一个（多了就不叫「危险」了） expected:<1> but was:<2>` |
| B3 把抽屉的底边改成压在底栏上 | `SessionDockLayoutTest > 竖屏 1080x2400…`、`槽位数变化…`、`别的屏幕尺寸也成立…`：`抽屉压在底栏上：DockRect(left=24, top=1188, …) vs DockRect(left=24, top=…` |
| B4 把 `ic_dock_more.xml` 里的 path 全删掉 | `DockIconsTest > 每个图标都有对应的 vector 文件`：`ic_dock_more.xml 里一条 path 都没有，画出来是空白`；`> 自绘图标是单色白…`：`MORE 没有用白色笔画，运行时 tint 会失效` |
| C1 槽位回到固定 56dp（改前的老毛病） | `SessionDockLayoutTest > 别的屏幕尺寸也成立…`：`小屏竖·六枚 第 0 枚槽位的触摸目标只有 98x168，小于 144px` |
| C2 缓动加一个过冲项 | `UiPaletteTest > 抽屉动效 200ms 上下、单调、不过冲` |
| C3 入口文案塞回 📁 | `FileTransferTextTest > 入口文案随传输数量变化，且不再带 emoji` |
| C4 键盘必须先开「更多」才到位 | `SessionOverlayTest > 键盘与文件从只看画面到能用只要一次点击`、`> 五枚槽位都是一次点击到位`、`> 互相切换来回四次也不会漂` |

**一条一开始没红的变异**：第一版 C4 改的是 `tap()` 的中间态（`copy(more = true)`），但 `tap()` 最后
还要过 `only(id)`，中间态被覆盖 —— 测试没红。这说明那条变异不成立（不是判据的问题），改成真正
的两步实现（`if (id == KEYBOARD && openId == null) return this`）之后拿到红。记在这里是因为
「红证据必须真的红」：没红就说明变异没碰到被测行为。

### 反向判据（防止「恒真」的绿）

- `SessionDockLayoutTest > 重叠判据是双向的`：相交必真、分开必假、边挨边不算重叠。
- `UiPaletteTest > 颜色判据不是恒真`：白字压白底 = 1.00:1，必须判红。
- `DockIconsTest > 缺文件名会找不到`：同一个查找逻辑对不存在的名字必须找不到文件。
- `SessionDockTest > 装不下的时候判据会红`：6 枚槽位对「≤5」必须判假。
- `SessionOverlayTest > 正是「一步到位」这条判据——两步的路径当场变红`。

### 门禁与其它

- `python tools/ci/runall.py`：**10/10 PASS**。
  dup **15973 / 1084738 = 1.4725%**，cap 16271，**headroom 298**，blocks 10，input_digest `44854b5b36c6`
  （在最终树 `c9c849d8` 上实测），
  `ratchet[stale]`（与基线不可比：代码变了；按红线**没有**刷新 `dup_baseline.json`）。
- `python tools/ci/runall.py --selftest`：**44/44**。
- `python protocol/codegen/gen.py --check`：12 file(s) up to date（schema_rev 22，49 消息，31 错误）。
- `:app:assembleDebug`：BUILD SUCCESSFUL。
- 未改 `tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json`（`rules_guard` 显示 changed=0）。

### 提交后自查发现并修掉的一个运行时崩溃（只有真机能撞）

自查 diff 时发现 `buildKeyboardSheet` 里还留着一句 `modifierButtons[spec] = btn as Button`：
特殊键按钮在 NYCD-126 之前是平台 `Button`，这一轮统一换成了 `barButton`（`TextView`），
而 `Button` 是 `TextView` 的子类，于是 **Kotlin 编译通过、756 条 JVM 单测全绿**（构造视图要
Robolectric，本仓库的单测一律不碰 `android.*`），但它会在**建输入区那一刻**抛
`ClassCastException` —— 装上这个包，点「键盘」就崩。

- 修法：直接赋值（那张表本来就是 `LinkedHashMap<SpecialKey, TextView>`），见第二个提交。
- 教训（写给下一轮）：**「为了迁就旧类型留下的 cast」是这一轮最容易漏的一类**。`as Button`
  在没有真实 View 树的地方永远是绿的；在真机（或 Robolectric）之前，唯一能挡它的是
  「改完回头读一遍 diff」这一步。这也正是真机验收本轮只能记 DEFERRED 的实际代价。

### APK（按用户新口令：只出包，由用户自己安装）

- 路径：`D:\CapyData\build\nycd142\NYCDesk-NYCD-142-app-debug.apk`（1,261,778 B）
- sha256 前 16 位：**`61f35a243c26de01`**
  （完整 `61f35a243c26de01d86747132caec9d773ecde96aa277b7c32e868d398cedb50`）
- 由本分支工作树构建（`D:/CapyData/build/nycd142` 为构建目录），**含上面那个崩溃修复**。
  本轮没有装到手机、没有抓图。

### 真机截图：DEFERRED

不在本轮做：用户新口令是「Android 只出 APK，由他自己安装」，而 `adb screencap` 只有在装了新包
之后才有意义。三步验法（用户自己装完后）：

1. `adb install -r D:\CapyData\build\nycd142\NYCDesk-NYCD-142-app-debug.apk`（或直接点安装包；**只 `-r`，不要 uninstall**），
   连一台被控端进会话，竖屏看：底部一条半透明底栏，六枚图标（键盘/文件/鼠标/画面/详情/更多），
   下面是「⌨ 键盘输入」那种小块已经没有了；点「键盘」应当直接弹出输入法且光标在输入框里。
2. 点「更多」：抽屉从底栏上方升起（200ms，无弹跳），第一行是红框红字「断开连接」；点开它应弹二次确认。
   抽屉与底栏之间应当有一条缝、绝不重叠；抽屉最多占半个屏幕多一点。
3. 转成横屏：底栏换到屏幕**右侧**竖排，抽屉在它左侧；再点「详情」，目标屏/画面/链路/丢弃都在一块里，
   转回竖屏后底栏回到屏幕底部、仍在屏内。

## PR

没有。按 CREW 红线存在本地分支，等 Captain 决定何时合进本地 `main`。
合并者注意：dup 的 `ratchet=stale` 需要在合并时跑一次 `--update-baseline` 并重签 `rules.lock.json`
（本轮按红线没有刷基线）。

## Needs

- Captain 决定合并时机；合并时刷新 dup 基线。
- 真机验收（截图）在用户装包之后：见上面的三步。若用户希望我代抓图，需要他明确放行使用手机。
- 摄像头入口（NYCD-140 的 Android 侧）落地时：`SessionDock.slots(cameraReady = true)` 会**替换**
  「画面」槽而不是追加，槽位数仍是 6；图标 `ic_dock_camera.xml` 已经画好，只需接上真实行为。

## Cost

一轮实施：`MainActivity.kt` 6313 → 5812 行（会话页 UI 的浮窗/锚点机制整体拆掉，净 −501 行；
`git diff --stat` 显示该文件 +725 / −1209 行的重排）。新增 3 个主源码文件（503 行）+ 8 个图标 +
5 个测试文件（35 条用例），删除 3 个主源码文件与 3 个测试文件。
Gradle 单测轮次约 12 轮（每轮 50–75s，含 4 轮红证据与 1 轮误红的排查）。

## Lesson

**「同时只能有一块」必须是状态，不能是摆放的结果。** 改前的六块浮窗每一块都「看起来没毛病」，
但它们各自持有一个锚点、各自设可见性，于是「互不遮挡」只能靠默认值碰巧错开 —— 横竖屏一换、
拖过一次，就必然叠在一起。把互斥做成一个纯 Kotlin 的 reducer、把几何做成一个纯函数之后，
「不重叠」「≤6 槽」「一次点击到位」才第一次成为**可以断言**的事实（而且这些断言都造过红）。

另外记一条过程教训：写变异式红证据时，**改动必须落在被测函数真正起作用的那一步**。第一次改
`tap()` 的中间态被后面的 `only()` 覆盖，测试没红 —— 那不是判据太弱，是变异没碰到行为。
