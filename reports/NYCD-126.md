# NYCD-126：键盘输入一次点击可达（入口挪出折叠容器）

分支 `feat/keyboard-one-tap`，base `5f8cfa01`（main，NYCD-124 合并后）。
代码提交 `830e7976`；本文件另有一笔文档提交，head sha 见下方「PR」一节。
同一份报告放在 `~/.capy/drive/captain-captain/reports/NYCD-126.md`。

## Outcome

改完了：从「只看画面」到「能敲字」由 **3 次点击（工具条最小化时 4 次）降到 1 次**，
而且那一次点击的是一个**永远在、不被任何折叠容器包住**的入口。

### 先量再改：改前到底几次点击

改前的结构（都在 `MainActivity.kt@5f8cfa01`）：

- 「面板」按钮在**「更多」面板里**（`toggleRow` → `panel`，`:2219`/`:2222`），而「更多」面板
  默认 `visibility = GONE`（`:2214`）—— 先点「更多」才看得见「面板」。
- 「面板」按钮本身 `:2329`（`barButton("面板") { toggleInputPanel() }`）。
- 控制面板里的输入框 `:2503-2515`；面板一旦是收起态，整段内容都是 `GONE`（`:2445`
  `sheetScroll.visibility = if (controlAnchor.collapsed) View.GONE else View.VISIBLE`）。
- 工具条本身还能最小化成一枚胶囊（`:2338` 「最小化」），收起后主条全藏。

按代码路径数（`setControlPanelOpen(true)` 会强制展开面板，所以「面板可能只显示胶囊」那一步
不会额外多一次点击）：

| 起始状态 | 点击序列 | 次数 |
|---|---|---|
| 工具条展开，控制面板此前被关过（`panel_input_visible=false`，**关过之后就是常态**） | 「更多」→「面板」→ 点输入框 | **3** |
| 同上但工具条已最小化 | 「展开」→「更多」→「面板」→ 点输入框 | **4** |
| 首装默认（`panel_input_visible` 默认 true，面板是胶囊） | 点胶囊展开 → 点输入框 | **2** |

三种里最坏的一种就是用户遇到的那种（他关过面板，画面里只剩一个小胶囊 + 工具条，找不到输入框）。
改前的手感问题是 3~4 次点击**且每一步都要先找到目标**：面板是浮动胶囊，工具条收起后连「更多」
都不在屏幕上。

改后：**1 次**。点常驻条上的「⌨ 键盘输入」→ 输入区展开 + 输入框拿焦点 + `showSoftInput`，
同一帧里三件事一起发生，没有「看得见但没焦点」的中间态。再点「收起键盘」= 清焦点 + 收 IME。
工具条最小化与否、面板开关与否，入口位置都不变。

### 根因

不是「按钮放得不够显眼」，而是**入口被套在三级可折叠容器里**：工具条（可最小化）→「更多」
（默认收）→ 控制面板（默认收起成胶囊）。键盘输入框是控制面板的子控件，于是「能不能打字」
被绑在「面板当前是展开还是收起」上；而面板收起时会主动 `clearFocus()` + `hideIme()`
（旧 `setControlCollapsed` / `setControlPanelOpen` / `applyPanelVisibility` 三处都这么做），
所以就算用户把面板留在屏上，它也必须先被展开才能输入。

以前没碰到这条，是因为 2026-11-30 那轮把入口从「更多」的缩放行挪到了工具条主条（信息面板），
但键盘输入**仍然住在控制面板里** —— 那次只修了「找得到信息面板」，没有动「打字要几跳」。

所以这次不是给按钮换位置，而是**把输入框搬出所有折叠容器**：新的常驻入口条是 stage 的直接
子控件，跟工具条、面板没有任何父子关系；同时把「面板开合」与「键盘焦点」解耦 —— 那三处
`clearFocus()/hideIme()` 全部删掉，因为它们维护的旧不变式（"输入框随面板一起藏起来"）已经不成立了。

### 改了什么（file:line）

新增：

- `apps/android/app/src/main/java/com/nycdesk/app/view/KeyboardDockLayout.kt`（新文件，53 行）：
  入口条默认锚点（`DEFAULT_X/Y = 0,0`，左上角）、宽度、入口行高度、两种文案
  （`OPEN_LABEL = "⌨ 键盘输入"` / `CLOSE_LABEL = "收起键盘"`），以及放这些数字的理由。
- `apps/android/app/src/test/java/com/nycdesk/app/view/KeyboardDockLayoutTest.kt`（新文件，6 例）：
  默认锚点不与其余四块浮动件的默认锚点互压（竖/横屏）、展开后整块落在输入法够不到的上半屏
  （竖/横屏）、展开后不压工具条/鼠标面板/控制面板、转屏后整块夹回屏内。

`MainActivity.kt`：

- `:1627-1717` `buildKeyboardDock()`：入口条本体。竖向排列 = 输入区（EditText + 十个特殊键）
  在上、入口行（[⌨ 键盘输入][信息]）在下 —— 收起/展开时入口行的位置不动。
- `:1720-1738` `setKeyboardOpen(open)`：展开/收起的唯一状态迁移。展开时 `dock.post { focusKeyboardField() }`；
  收起时 `clearFocus()` + `hideIme()` + `releaseAllKeys("keyboard_closed")`（特殊键行藏起来后
  锁存的 Ctrl/Alt 不再有任何地方显示）。
- `:1740-1742` `toggleKeyboardInput()`；`:1748-1760` `focusKeyboardField()`（requestFocus +
  `showSoftInput`，并打一行 `keyboard_input focus=… ime=requested` 供真机验收读 logcat；
  连点两下的竞态在这里短路）。
- `:1761-1788` `placeKeyboardDock()`；`:1793-1807` `loadKeyboardAnchor()` / `persistKeyboardAnchor()`
  （键 `KEY_KEYBOARD_DOCK_ANCHOR`，`:3491`）。收起态**不记住**，见函数注释。
- `:1306-1405`：`FloatingTarget` 增加 `KEYBOARD_DOCK` 及 5 个访问器分支 —— 位置走与其余浮块
  同一套 `ToolbarAnchor` 归一化锚点与 `FloatingToolbar.place` 夹取。
- `:2769-2770`：入口条在 `infoWindow` 之后、断线浮层之前加入 stage —— 永远是浮动件里最上层。
- `:2192`（stage 布局回调）、`:5752`（`onConfigurationChanged` 的重排）、`:5859`（`enterSessionUi`）
  都补了 `placeKeyboardDock()`：转屏 / 换分辨率 / IME 改变可视区之后都会重新夹一次。
- `:2699-2701`：控制面板里的输入框与特殊键行整段删除；`:2628` 表头「键盘输入」→「目标屏 / 连接详情」，
  `:2606` contentDescription 同步。
- `:2406-2410`：工具条上的「信息」按钮删除，改由常驻条上的「信息」入口承担（不留两条路）。
- `:2043-2045`（`setControlCollapsed`）、`:2062-2063`（`setControlPanelOpen`）、`:2111-2113`
  （`applyPanelVisibility`）：三处「面板开合顺带清焦点 / 收 IME / 抬键」删掉 —— 根因修复。
- `:1899-1911`：`hideImeIfInfoFocusLost()` 删除，`setInfoPanelOpen(false)` 只停心跳（关信息面板不该动键盘）。
- `:2157-2166`：stage 的 z 序注释同步成新的六块。

`reports/stage-b-metrics.md`：门禁 `metrics` 重生成（Android 平台层 45→46 文件、8279→8394 行）。

### 判据与红证据

能钉在 JVM 单测这一层的（纯几何 / 文案），每条都造过红：

| 判据 | 绿 | 怎么让它红（实测） |
|---|---|---|
| 入口默认不压其余四块浮动件（竖/横屏） | `KeyboardDockLayoutTest` 6/6 通过 | 把 `DEFAULT_Y` 改成 `1.0`（贴底）→ 竖屏红：`与工具条重叠：Box(left=6, top=831, right=166, bottom=867) vs Box(left=13…`，横屏红；4/6 失败 |
| 入口展开后不压控制面板 | 同上 | 把 `DEFAULT_X` 改成 `0.78`（控制面板的默认位置）→ 横屏红：`与控制面板重叠：Box(left=553, top=6, right=713, bottom=42) vs Box(left=444, top=18, right=74…`，2/6 失败 |
| 展开后整块在输入法够不到的上半屏 | 同上 | `DEFAULT_Y = 1.0` → `展开后的输入区下沿 387 越过了 216`（竖屏） |
| 转屏后整块夹回屏内 | 同上（`FloatingToolbar.place` 的既有夹取 + 本轮 4 个拖过的锚点各算一遍） | 本轮没单独造红：它钉的是既有 `place()` 的夹取，红证据在 `FloatingToolbarTest` |

两次实验都做完后常量已还原（`DEFAULT_X = 0.0`、`DEFAULT_Y = 0.0`），再跑全量得到绿。

**钉不到的（DEFERRED）**：`hasFocus()` / IME 是否真的弹出，是 Android 框架行为，本仓库单测只有
JUnit（`unitTests.isReturnDefaultValues = true`，无 Robolectric、无 instrumentation —— MIUI 上
test APK 装不上，见 `DebugGestureProbe` 注释），JVM 层断言 `EditText.hasFocus()` 只会读到桩值。
所以这一条按「真机三步」验收，用代码里已埋好的 logcat 行判读。

真机三步验法（不需要 adb install 以外的任何准备；APK 归属必须写清：本分支 `830e7976` 构建的
`app-debug.apk`）：

1. 连上任意一台被控端，**先把工具条最小化成胶囊**（点「最小化」），确认画面上仍能看到左上角的
   `[⌨ 键盘输入][信息]`，且它没有被工具条/面板盖住。
2. 点一次「⌨ 键盘输入」，**立刻**检查两件事：系统输入法弹出来了；`logcat -s NYCDESK` 里有
   `keyboard_input focus=1 ime=requested`（同一帧还会有一行 `keyboard_dock_open=true`）。
   此时直接敲一个 `a`，被控端记事本里应出现一个 `a` —— 不需再点输入框。
3. 点一次「收起键盘」，检查输入法收起、`logcat` 里没有残留焦点（再敲键盘不会再发字符）；
   然后转屏一次，确认入口仍在屏内、位置还是原来的锚点。

### 验证

```
cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks
→ BUILD SUCCESSFUL；test-results XML 汇总 TOTAL 685 / FAILED 0 / SKIPPED 2
  （基线 679，本轮新增 6；`--rerun-tasks` 加了，不是 FROM-CACHE 假绿）
python tools/ci/runall.py
→ 10/10 PASS
  dup ratio=0.01439 threshold=0.03 cap=15519(ratio) headroom=631 blocks=10
  ratchet[stale]：input_digest 变了（基线 b70b5e2a4e73 → 本次 7694d90c858d），本轮不报警
  boundary violations=0 / common_sync missing=0 / contract 29 项 / scancode / secret leaks=0 /
  trustpin violations=0 / authgate 40/40 / metrics reuse=0.6936 / rules_guard changed=0
python tools/ci/runall.py --selftest
→ SELFTEST 44/44 DETECTED -> OK
```

dup 基线、`rules.lock.json` 一个字没动（`rules_guard changed=0 added=0 removed=0`），按约定由合并者刷。

### 没做到的 / 需要知道

- **真机未验**（DEFERRED 同上）：本线程没有碰手机，也没有 `adb install` —— 按共享设备规则，
  装 APK 要先报 Captain 排时间窗。IME 是否真弹出、遮挡关系是否如测试所算，只有真机能定。
- `DOC/visual-acceptance/find_ime_field.py` 与 `collect_ime_phase.sh` 是按旧布局的截图特征找输入框的
  （它按 `#161B22` 色带 + 「键盘输入（点此唤起软键盘）」这行不可聚焦的 TextView 定位）。那行标签
  已经不存在了，**这两个脚本会失效**；它们是验收工具不是门禁，本轮没改（改法要先跑一轮新截图）。
- 横屏手机上，如果用户**同时**打开信息面板，展开后的输入区会与信息面板默认位置有重叠
  （测试里横屏只断言不压工具条/鼠标/控制面板，理由写在测试注释里）。两者都可以拖走，
  且入口条永远在最上层，所以入口本身不会被压住。

## PR

没有 PR、没有 push（用户 2026-11-26 明确暂不同步 GitHub）。本地分支：

- 分支 `feat/keyboard-one-tap`
- 代码提交 `830e7976`（`830e7976f399c3d27b8119b86a065d8c2492084a`）
- 本报告是分支上的下一笔提交，最终 head sha 见交付消息（报告提交在代码之后，所以 head ≠ 830e7976）

改动的验收命令就是上面那三条，合并者拉下来直接跑。

## Needs

没有要拍板的事。合并进本地 main 由 Captain 决定 —— 合并时注意本分支只碰了
`apps/android/app/src/main`（MainActivity + view/KeyboardDockLayout.kt）、`app/src/test`（新增一个
测试类）与门禁重生成的 `reports/stage-b-metrics.md`。

真机验收（上面三步）需要一台被控端 + 装本分支 APK，按共享设备规则先报时间窗。

## Cost

本线程约 1300 万 token（含推理），本线程模型 `deepseek/deepseek-v4.1-flash-ads`，计费 $0.00（no_charge 路由）。

## Lesson

**「入口不够显眼」和「入口住在折叠容器里」是两件事。** 2026-11-30 那轮把信息面板的按钮从「更多」
挪到工具条主条，看起来是同一个诉求（"找不到面板的开关"），但它没碰真正的约束：键盘输入框是
控制面板的子控件，而控制面板默认收起、收起时还会主动清焦点。同一句话第二次以「键盘输入不方便」
回来，说明上一轮修的是表面 —— 这次的做法是先数清从画面到能打字的点击序列、再问「每一步为什么
存在」，答案指向的是父子关系而不是摆放位置。

推论：**折叠态的开关不该顺带改变别的东西聚焦不聚焦**。旧代码里三处 `clearFocus()/hideIme()` 都是
在维护「输入框随面板一起藏起来」这条不变式，这条不变式一旦随着搬家失效，剩下的就只有「关个面板
顺手把我正在打的字弄丢了」。
