# NYCD-186 日志盒可收起 + 主页改名 + 两级返回

分支 `fix/NYCD-186-android-logbox`，叠在 `d6df37da`（简化批次）上，只动 `apps/android/`。**未 push、未开 PR。**

## 三问

- 日志盒的「展开/收起」文字按钮：必须=是；客户需要=是；缺了达不到要求=是（用户报「打开后无法关闭」，原来只有展开没有收起）。
- 删掉「清除」后面那枚三角：必须=是；客户需要=是；缺了达不到要求=是（它与「查看全部」在用户眼里是同一件事，是这次报的另一半）。
- 展开态记住、不新增设置项：必须=是；客户需要=是；缺了达不到要求=否 —— 但它进的是既有界面偏好，不是设置项（三问答完后仍保留，因为「不要新增设置项」是限制条件不是否决条件）。
- 「角色选择」改「主页」：必须=是；客户需要=是；缺了达不到要求=是（用户明确要改，且导航标签就是这个字）。
- 返回手势两级 + 退出确认：必须=是；客户需要=是；缺了达不到要求=是（以前一次边缘内滑就退出进程）。

## 改了什么

### 1. 日志盒：有展开就必须有收起，三角删掉

`view/UiWidgets.kt` 的 `Collapsible`：

- 标题行最右那个 `chevron`（尖角字形）换成**文字开关** `toggle`，文案来自 `LogBoxActions.toggleLabel(open)`：
  收起时写「展开」，展开时写「收起」——按钮上永远是下一步能做的事；
- 它自己可点（就地切换），标题行整行也仍然可点；两者的 `contentDescription` 都带完整一句（读屏能听到「收起 最近记录」）；
- 「查看全部」「清除」仍然插在开关**左边**（开关位置固定，不许被动作挤走），所以标题行右侧现在是三个语义互不重叠的文字：**查看全部 · 清除 · 收起/展开**。

`view/LogBoxActions.kt`：新增 `EXPAND_TEXT`/`COLLAPSE_TEXT`/`toggleLabel(open)`（JVM 可测，界面不自己拼字）。

展开态记忆：`MainActivity` 新增 `loadLogBoxOpen(key)` / `saveLogBoxOpen(key, open)`，两个日志盒（主控页、被控端页）各自用 `KEY_LOG_BOX_OPEN_CONTROLLER` / `KEY_LOG_BOX_OPEN_CONTROLLED` 读写，`LogBox.onToggled {}` 在切换时落盘。
**没有新增设置项**：设置清单里没有、也不该有这一行（默认收起 —— 日志是出问题才看的东西）。

### 2. 「角色选择」→「主页」

`AppShell.Page.ROLE("主页", "主页")`、`navDescription` 改成「主页：选择主控端还是被控端」、两处注释同步。
页面内容（hero + 主控端/被控端两张卡）一个字没动。界面源码里 `角色选择` 已 grep 不到（`AppShell.kt` / `MainActivity.kt` 各一条断言钉住）。

### 3. 返回手势：一次回上一页，主页连滑两次才问退出

新增 `view/BackPolicy.kt`（纯 Kotlin）：`decide(onHome, sinceLastBackMs) → NavigateBack / ShowExitConfirm / Ignore`，
窗口 `DOUBLE_WINDOW_MS = 2000`；时钟回拨（负数）按「不是连续两次」处理。退出确认的标题/正文/按钮文案也在这里（`EXIT_TITLE/EXIT_MESSAGE/EXIT_CONFIRM/EXIT_CANCEL`），正文写清「退出后正在进行的会话会断开」。

`MainActivity`：

- `handleBack()` 只做一件事：调 `BackPolicy.decide` 并执行结论 —— `NavigateBack` → `showPage(主页)`；`ShowExitConfirm` → `confirmExitApp()`；`Ignore` → 只记时间；
- **主页 = 主页这一页正在显示**（整页日志盖在上面时不算，那时返回先回主页）；
- `confirmExitApp()`：`AlertDialog`，确认按钮用危险色（`R.color.nyc_danger`）、点了才 `finish()`；取消什么都不做（负按钮传 `null`）；
- 没有 `moveTaskToBack`，也没有「返回键直接 finish()」。

**与要求的一处偏差（需要 Captain 知道）**：要求里首选 `OnBackPressedDispatcher`，但本模块 **没有任何 androidx 依赖**（`app/build.gradle.kts` 的 `dependencies` 只有 junit），用它就得新增 `androidx.activity`，与「不新增依赖」冲突。
实际做法：API 33+ 注册框架自带的 `OnBackInvokedCallback`（`onBackInvokedDispatcher.registerOnBackInvokedCallback`，预测性返回的现代入口），24–32 只有 `onBackPressed()` 这一条框架 API（`@Suppress("DEPRECATION")`）；两条都只调同一个 `handleBack()`。若要求必须是 dispatcher，则需要放行 `androidx.activity` 依赖。

## 断言与改坏→红

| 验收 | 断言 | 位置 |
| --- | --- | --- |
| ① 设置页滑一次 → 回主页 | `decide(onHome=false, since=null/0/100/2000/60000)` 全为 `NavigateBack` | `BackPolicyTest.oneBackOutsideHomeGoesBackToHome` |
| ② 主页滑一次 → 不动 | `decide(true, null) == Ignore` | `firstBackOnHomeDoesNothingAtAll` |
| ③ 2 秒内两次 → 确认框 | `0 / 1999 / 2000` 全为 `ShowExitConfirm`；`2001`、`-5` 为 `Ignore` | `secondBackWithinTheWindowAsksBeforeExiting`、`backAfterTheWindowIsANewFirstBack…` |
| ④ 确认 → 进程结束 | `BackPolicy.decide(` 在 Activity 里只出现 1 次；`-> finish()` 只出现 1 次（就在退出按钮里）；无 `moveTaskToBack` | `theActivityOnlyExecutesThePolicyAndNeverExitsOnOneSwipe` |
| ⑤ 取消 → 留在主页 | 负按钮传 `null`，文案常量 `取消` | 同上 + `theExitDialogSaysTheSessionWillDrop` |
| ⑥ 标签/标题是「主页」 | `Page.ROLE.title/navLabel == 主页`；两处源码无旧标签；`AppShellTest` 的导航标签表 | `theFirstNavItemIsCalledHomeNotTheOldLabel` |
| 日志盒 ①③ | `toggleLabel(false)=展开`、`toggleLabel(true)=收起`；`UiWidgets.kt` 里没有任何尖角字形/`chevron` 字段，开关可点 | `theToggleIsAWordSoItCanSayCollapse`、`theHeaderHasAWordToggleAndNoChevronGlyph` |
| 日志盒 ④ | 清完正文 = 空态那句、缓冲为空（原有） | `clearLeavesTheEmptyState` |
| 日志盒 ⑤ + 两页一致 | 两个页面各有「清除」「查看全部」；`showLogPage()` 仍在 | `bothPagesLogBoxesCarryClearAndViewAll` |
| 展开态记忆 | 两个日志盒各 1 处 `onToggled` + 各 1 处 `loadLogBoxOpen`；没有设置项 | `bothLogBoxesRememberTheirOpenStateWithoutASettingsRow` |

改坏→红（三处同时改回旧行为，跑两个类）：

1. `UiWidgets` 开关退回尖角字形（`if (open) "▾" else "▸"`）；
2. `MainActivity` 删掉主控页那行 `logBox.onToggled { … }`；
3. `BackPolicy.decide` 把「主页第一次返回」改成 `ShowExitConfirm`（等于旧行为：一滑就退）。

结果：`14 tests completed, 3 failed` —— `theHeaderHasAWordToggleAndNoChevronGlyph`、`bothLogBoxesRememberTheirOpenStateWithoutASettingsRow`、
`firstBackOnHomeDoesNothingAtAll`。拷回备份后全量 **1162/0/3**。

## 全量验证

| 命令 | 结果 |
| --- | --- |
| `:app:testDebugUnitTest --rerun-tasks` | **1162 通过 / 0 失败 / 3 跳过**（123 个类；上一批基线 1152/0/3，+10 = `BackPolicyTest` 7 + `LogBoxActionsTest` 3） |
| `:app:assembleDebug` | BUILD SUCCESSFUL，sha256 前 16 **`a06e9fb825c68331`**；解包 dex：`角色选择` 不在包里，`主页`/`退出 NYCDesk？`/`退出后正在进行的会话会断开`/`收起`/`查看全部` 都在 |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=25） |

门禁数字：`dup` 0.014483 / cap 21387 / headroom **737** / digest `71c93cc76609`（ratchet `stale`，代码变了；不动基线）；
`boundary` 0 违规（`apps/android/app/src/main` 12699 LOC < 15000）。

## 追加：注释错位修复（零行为变化）

合入前发现一处我自己造成的注释错位：返回处理插在 `loadLogBoxOpen` 上方，它的 KDoc 脱离了函数、
叠在 `installBackHandler` 的文档前面。已把这段 KDoc 挪回函数上方，并补上「为什么它结构上不是设置项」：

> 设置页的每一行都要经 `settingsRow`/`settingsAction`，而那两个入口开头就
> `requireNotNull(SettingsCatalog.item(id))` —— 没登记进 `SettingsCatalog` 的键根本渲染不出来（会直接崩）。
> 所以 `log_box_open_controller` / `log_box_open_controlled` 只活在界面偏好 `nycdesk` 里，不是设置清单的一项。

这个论证比「我 grep 过没有」强：它把「不能是设置项」变成了结构约束。

## 没做到 / 未验证

- **真机未验（DEFERRED）**：返回手势的实际手感（两次之间 2 秒是否够）、预测性返回在 33/34 上的表现、日志盒展开后与页面滚动的关系，都只能上机看。三步验法：
  ① 设置页从边缘内滑一次 → 回主页（不退出）；
  ② 主页内滑一次 → 页面不动；2 秒内再滑一次 → 弹「退出 NYCDesk？」，点「取消」留在主页；
  ③ 主控页日志盒点「收起/展开」来回切；杀掉进程重开 → 保持上次状态；标题行里没有三角，右侧只有「查看全部 · 清除 · 收起」三处文字。
- `reports/NYCD-185.md` 里仍有几处「角色选择」的历史记录，是当时的报告，没有回改（验收按「界面源码 grep 不到」执行）。
- 与要求的一处偏差（`OnBackPressedDispatcher` 需要新增 androidx 依赖，见上）等 Captain 裁定。
