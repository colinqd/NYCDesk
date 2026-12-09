# NYCD-196 Android 连接日志：整页日志关不掉 + 删掉「展开」

分支 `nycd196`，代码提交 `769a6f6adaff22dff9f7e3e67ea7a2050810987d`（父提交 `12d605bc`），
报告提交 `03ebeb1f4a5d600a8a65fed36effbf172c2b4991`（本文件）。
所有构建在 worktree `C:\Users\DHL\.capy\worktrees\jam_01M9C3F7GHNRA977Y19B64XN8C\repo` 里跑，主工作区只读。

## 1. 一句话结论

整页日志「关不掉」的根因是**只有入口、没有出口**：整页日志借走页面区域后没有任何页内关闭控件，
而唯一的程序出口（系统返回）硬编码回主页 —— 现在页内加了「‹ 返回」、返回改为回到打开日志的那一页，
两条路都不触发退出；「展开/收起」连同它的三个符号、两个展开态键与可折叠壳一并删掉，日志盒固定展示最近两行。

## 2. 整页日志打开后关不掉

### 2.1 复现路径（模拟机 `nycdesk-test`，API 34，与真机同版 `0.4.1`/`versionCode 401`）

1. 主控端页（或 `被控端` 页）滚到底部「连接日志 → 最近记录」标题行，点「查看全部」；
2. 整页日志打开（顶栏标题变「日志」）；
3. 按一次 `KEYCODE_BACK` —— 修改前**落在「主页」，不是打开它的那一页**，会话中的画面一起消失。

修改前的模拟机实测（`adb -s emulator-5556 shell input keyevent KEYCODE_BACK`）：
`text="NY" text="NYCDesk" text="主页"`（从 `主控端` 页进日志页，返回后是主页）。

### 2.2 根因（两层，都在代码里）

**第一层：页内零关闭控件 —— 入口搬进日志盒时只搬了入口，没有给它补出口。**
`buildLogPage()`（改前 `MainActivity.kt:1877`）只渲染「标题 + 连接日志卡 + 清空日志」：顶栏那一行是
`ui.pageTop` 给的标题与徽标，**没有返回/关闭**；底栏四项在 `showLogPage()` 里全部 `isSelected = false`，
导航里也没有「日志」这一项，所以打开后屏幕上没有任何一处能读成「回去」。
NYCD-186 把入口从常驻顶栏（`ui.action(AppShell.LOG_TITLE)`）挪进日志盒时，入口换了地方，
这个页面从 2ef3b263 起就一直没有关闭控件 —— 以前用户至少还能看见顶栏那颗按钮，现在入口埋在两页底部，
进去之后连一个可点的「后退」都没有。**为什么以前没发现**：NYCD-186 的验收点是「入口只有一处」「展开态要记住」，
没有一条断言问过「这页怎么出去」；`BackPolicy` 的单测只覆盖 `onHome` 的两种取值，整页日志不在它的输入里。

**第二层：唯一的程序出口不回到来源页。**
`handleBack()`（改前 `MainActivity.kt:5278`）在 `BackPolicy` 判出 `NavigateBack` 时固定
`showPage(AppShell.Page.ROLE)`。整页日志不会改 `currentPage`，所以从主控端进日志、按一次返回，
人被扔到主页；如果会话正在进行，`pageController` 被 `GONE`，会话画面一起被盖掉 ——
用户看到的是「日志页没关，我被踢到别处」，读出来就是「关不掉」。

### 2.3 改法（都在日志相关函数内）

- `buildLogPage()` `MainActivity.kt:1876–1934`：标题行最左加页内关闭控件
  `ui.action(LogBoxActions.CLOSE_TEXT) { closeLogPage() }`，文案「‹ 返回」，
  `contentDescription = "返回上一页（关闭日志）"`。
- `showLogPage()` `MainActivity.kt:1931–1951`：打开时 `logReturnPage = currentPage`。
- 新增 `logReturnPage` / `isLogPageOpen()` / `closeLogPage()`
  `MainActivity.kt:5335–5350`：关闭 = `showPage(LogBoxActions.returnPageOnClose(logReturnPage))`。
- `handleBack()` `MainActivity.kt:5298–5322`：先判
  `LogBoxActions.backClosesLogPage(isLogPageOpen())`，成立就清掉 `lastHomeBackAt`、关日志页并返回，
  不再进入 `BackPolicy`；因此**一次返回只关一层，不会被两级退出吃掉**。
- `onHomePage()` `MainActivity.kt:5292–5293`：改用 `isLogPageOpen()`（顺带避开 `pageLog` 未初始化的读）。
- 判据抽在 `view/LogBoxActions.kt`：`backClosesLogPage(pageOpen)` 与 `returnPageOnClose(origin)`，
  纯 Kotlin、JVM 单测直接钉。

三种关闭方式：

| 方式 | 结论 | 证据 |
|---|---|---|
| 页内关闭控件 | 有（「‹ 返回」，页标题行最左） | `uiautomator` 抓到 `text="‹ 返回" content-desc="返回上一页（关闭日志）"` |
| 系统返回 / 返回手势一次 | 有，且只关这一层 | `KEYCODE_BACK` 后回 `主控端`，`topResumedActivity` 仍是 `com.nycdesk.app/.MainActivity` |
| 点页面外部 | **形态不适用** | 整页日志是 `pageHost` 里的一页（借走页面区域、与四个页面平级切换），不是对话框/浮层，没有「外部」可点 |

### 2.4 模拟机证据（最终 APK，`adb -s emulator-5556`）

日志页打开后（`uiautomator dump`）：

```
text="‹ 返回" ... clickable="true" bounds="[60,234][188,333]" content-desc="返回上一页（关闭日志）"
text="日志"   bounds="[342,106][860,158]"      ← 顶栏标题
text="连接日志" bounds="[88,413][761,469]"
text="00:48:21  界面就绪（版本 0.4.1）&#10;00:51:49  端点：…&#10;00:51:50  开始连接 …（全文 5 行）"
```

1）点「‹ 返回」（tap 124,283）后：

```
text="NY" text="NYCDesk" text="主控端"
topResumedActivity=ActivityRecord{89a444e u0 com.nycdesk.app/.MainActivity t14}
```

2）重新从「查看全部」进日志页，按 `KEYCODE_BACK` 后：

```
text="NY" text="NYCDesk" text="主控端"
topResumedActivity=ActivityRecord{89a444e u0 com.nycdesk.app/.MainActivity t14}
```

3）从 `被控端` 页进日志页按返回：回 `被控端`（不是主页），App 仍 resumed。

日志盒的两行预览（同一会话里 5 行缓冲，盒子只显示最后两行）：

```
text="00:51:50  连接阶段：正在连接信令服务器：10.0.0.11:7812…&#10;00:52:00  失败：连不上信令服务器 …（超时）…"
```

整页日志同时给出全部 5 行（上面 2.4 第 1 段的 dump）。

## 3. 展开 / 收起删了什么（逐项）

| 文件 | 符号 | 改前行号 | 处置 |
|---|---|---|---|
| `view/LogBoxActions.kt` | KDoc「就地展开/收起的两个文字」 | 19–24 | 删 |
| `view/LogBoxActions.kt` | `EXPAND_TEXT = "展开"` | 25 | 删 |
| `view/LogBoxActions.kt` | `COLLAPSE_TEXT = "收起"` | 27 | 删 |
| `view/LogBoxActions.kt` | `fun toggleLabel(open: Boolean)` | 29–30 | 删 |
| `MainActivity.kt` | `KEY_LOG_BOX_OPEN_CONTROLLER` / `KEY_LOG_BOX_OPEN_CONTROLLED` | 4500–4502 | 删（含上面那行说明） |
| `MainActivity.kt` | `loadLogBoxOpen(key)` | 5315–5316 | 删 |
| `MainActivity.kt` | `saveLogBoxOpen(key, open)` | 5318–5320 | 删 |
| `MainActivity.kt` | 主控页 `ui.logBox("最近记录", loadLogBoxOpen(...))` | 1592 | 改 `ui.logBox("最近记录")` |
| `MainActivity.kt` | 主控页 `logBox.onToggled { … }` | 1595 | 删 |
| `MainActivity.kt` | 被控页 `ui.logBox("最近记录", loadLogBoxOpen(...))` | 1712 | 改 `ui.logBox("最近记录")` |
| `MainActivity.kt` | 被控页 `logBox.onToggled { … }` | 1715 | 删 |
| `view/UiWidgets.kt` | `Ui.logBox(title, open)` 的 `open` 形参 | 205 | 删形参 |
| `view/UiWidgets.kt` | `LogBox.isOpen()` / `setOpen()` / `onToggled()`、内部 `Collapsible` 壳与 `ScrollView` 正文 | 492–534 | 删；`LogBox` 改为标题行 + 固定两行预览 |
| `view/UiWidgets.kt` | `Collapsible.apply()` 里对 `LogBoxActions.toggleLabel` 的调用 | 481–483 | 删引用；改用 `Collapsible` 自己的私有 `toggleLabel`（「本机网络地址」那块仍用它，与被删除的日志盒展开无关） |
| `view/ConnectLog.kt` | KDoc「默认收起，展开后等宽可滚动」 | 9 | 改为「日志盒只做最近两行的预览，全程在整页日志里看」 |
| `view/ConnectLog.kt` | 新增 `tailText(maxLines, zone)` + 私有 `render(...)` | — | 尾部预览的唯一实现 |
| `test/.../LogBoxActionsTest.kt` | `theToggleIsAWordSoItCanSayCollapse` / `theHeaderHasAWordToggleAndNoChevronGlyph` / `bothLogBoxesRememberTheirOpenStateWithoutASettingsRow` | 57–96 | 删 |

删完的形态：日志盒 = 标题（「最近记录」）+ 右侧「查看全部」「清除」（原位、文案不变）+ 固定两行尾部预览
（`maxLines = LogBoxActions.PREVIEW_LINES = 2`，`ellipsize = END`）。没有折叠开关、没有展开态存储、没有持久化键。

**越界说明（1 处，需要合并时留意）**：`view/UiWidgets.kt` 不在任务书列的允许文件里，但 `EXPAND_TEXT/COLLAPSE_TEXT`
的唯一消费者就是 `UiWidgets.kt` 里 `LogBox` 套的 `Collapsible.apply()` —— 不碰它编译不过。
改动只限于 `LogBox`（重写）与 `Collapsible.apply()` 的一处文案引用（`UiWidgets.kt:368–575`），
`net/**`、`media/**`、`input/**`、`AndroidManifest.xml` 一行未动。

**遗留 1 行（未删，已在边界外）**：`res/values/dimens.xml:18` 的 `nyc_log_max_height` 现在没有消费者了。
删它要动 `dimens.xml`（不在我的边界里，怕和界面线程撞），留给合并时一并去掉。

## 4. 测试、APK、分支

- JVM 单测：改前 **1162 / 0 / 3**（`failures / errors / skipped` 前的用例数口径与任务书一致）→ 改后
  **1168 / 0 / 3**，`./gradlew :app:testDebugUnitTest --rerun-tasks` **BUILD SUCCESSFUL**（`--rerun-tasks` 已带）。
  净 +6：删 3 条展开态断言，加 3 条 `ConnectLogTest`（尾部预览 / 空态一致 / 非正行数拒绝）+
  6 条 `LogBoxActionsTest`（无展开符号、日志盒不套折叠壳、页内有关闭控件、返回不吃退出确认、
  关页回到来源页、日志盒只留尾部两行）。
- **每条新断言都试红过**（一次性注入 6 处破坏后跑测试，再全部还原）：
  1. `returnPageOnClose` 固定回 `ROLE` → `closingReturnsToThePageThatOpenedIt` 红；
  2. 把 `EXPAND_TEXT` 加回 `LogBoxActions` → `theLogBoxHasNoExpandToggleLeft` 红；
  3. 删掉 `buildLogPage` 里的关闭控件 → `theWholePageLogHasAnInPageCloseControl` 红；
  4. `tailText` 改 `take`（取头部）→ `tailTextKeepsOnlyTheLatestLines` 红；
  5. `backClosesLogPage` 判定挪到 `BackPolicy.decide` 之后 → `anOpenLogPageSwallowsTheBackPressBeforeTheExitDialog` 红；
  6. 日志盒仍 `box.setText(text)`（全文）→ `theLogBoxKeepsOnlyTheLatestLinesInView` 红。
  （首轮 4 红，第 5、6 两条第一版写得只盯到注释/中间变量，加严后重跑各红一次，才计入。）
- APK（debug，含本提交）：
  **保留副本** `C:\Users\DHL\.capy\work\nycd196\app-debug.apk`（构建原位置是 worktree 里的
  `apps/android/app/build/outputs/apk/debug/app-debug.apk`；worktree 已按规程删除，副本与构建产物 sha 一致）。
  sha256 `baa26e3b5de154bf372157fbe48e459ab6e4ef7cebd0f831f141d216fda23e34`（前 16 位 `baa26e3b5de154bf`），
  **1,859,930 字节**，`versionName 0.4.1 / versionCode 401`（`VERSION` 未变）。
  重建同一份：`git checkout nycd196` 后 `./gradlew :app:assembleDebug`。
- 门禁：`python tools/ci/runall.py` **10/10 PASS**；`--selftest` **44/44**。
  dup：`ratio=0.014395`，`cap=21603`，`headroom=871`，`tokens=20732/1440204`，`files=1002`，
  `input_digest=b3786ec16509`（与基线 `4a68cf852f87` 不可比 → 报 `stale`，**未刷新基线、未改阈值**；
  cap 比任务书里的 21589 高 14 是比例制跟着总 token 涨，`rules_guard changed=0`）。
- 分支 + head：`nycd196`，代码提交 `769a6f6adaff22dff9f7e3e67ea7a2050810987d`，报告提交/分支 head `03ebeb1f4a5d600a8a65fed36effbf172c2b4991`
  （本地提交，未 push、未开 PR）。

## 5. 三问

- **删「展开/收起」**：必须=否（日志盒回答「刚刚发生了什么」，两行足够）；客户需要=否（用户原话直接要求删）；
  缺了达不到要求=否（删掉之后「查看全部」仍然给全程，信息没有一条是它独有的）→ **删**。
- **加「‹ 返回」关闭控件 + 返回回来源页**：必须=是（没有它整页日志就没有可点出口，用户已经报障）；
  客户需要=是（「打开后无法关闭」是用户报的两条之一）；缺了达不到要求=是（只剩系统返回，
  且以前那条还回错页）→ **加**。

## 6. 未做 / 边界

- 真机 `.217`（Android 16）**一行命令都没碰**：验证全在 AVD `nycdesk-test`（API 34）。本机没有 android-36
  系统镜像，无法在 API 36 上复跑；API 36 只对 `targetSdk 36` 停止派发 `onBackPressed`，本模块 `targetSdk 34`，
  且现在页内关闭控件不依赖返回键 —— 用户侧请按「查看全部 → 点‹ 返回」验一次。
- 不新增依赖（仍是 0 个 androidx）；`net/**`、`media/**`、`input/**`、`AndroidManifest.xml` 未动。
