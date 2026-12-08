# NYCD-186 修复批次：下拉只有一条 / 添加即覆盖 / 默认服务器删不掉 / 新建表单预填

分支 `fix/NYCD-186-dropdown-bugs`（从 `main@9cde373e` 起），只动 `apps/android/`，两次本地提交：
`65ec31f5`（四条 bug + pin 自动驾驶）+ 本报告末尾的追加提交（`firstUse` 断言）。**未 push、未开 PR**。
本轮把用户报的四条 bug 按根因修掉，并按用户 07:57 的裁定把「服务端 pin」改成自动驾驶（表单里不再让用户敲十六进制）。

## 根因（先归因）

四条现象是**一个根因 + 一条独立设计缺陷**：

1. `MainActivity.serverForm(existing = null)` 把 `currentServer()?.addr` 预填进「地址」输入框。
   `currentServer()` 在没有保存项时会返回端点配置给的**建议值**（`apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt:5108`），
   于是每次点「添加」，地址框里都躺着同一个地址；
2. 保存走 `ServerBook.upsert`，而它是**按地址合并**的（`ServerBook.kt:128`，同地址 = 编辑那一条，这是对的：
   用户粘「码@地址」不该产生两条）。两次相加 = 一条记录被反复改名；
3. 所以下拉里始终只有 1 条（`ServerListModel.dropdown` 本来就渲染全部 `saved`，没有截断），
   名称是最后一次输入的那个 —— 用户看到的是「添加会覆盖」；
4. 直连目标表单同因：`directTargetForm` 预填 host/port（端口还是 `loadDefaultPort()`），
   所以「添加被控端」也只是在改同一条。

「默认服务器删不掉」是另一条：**建议值来自端点配置，根本不在服务器表里**。删掉保存项后，
`currentServer()` 又回落到建议值，下拉里那条原样回来 —— 看起来就是「有一个删不掉的默认服务器」。
旧实现里没有任何地方记录「用户不要这个建议值」。

## 修法

| 现象 | 改法 | 证据 |
| --- | --- | --- |
| 新建表单预填 | 新增 `view/FormDefaults.kt`：**新建 = 三个空串，编辑 = 那条自己的值**；直连同改 | `FormDefaults.kt:32`、`:43`；`MainActivity.kt:5460`、`:5674` |
| 添加即覆盖 | 上面的预填去掉之后，`upsert` 的按地址合并就只作用于「真的同一个地址」 | `ServerBookTest.threeDifferentAddressesStayThreeInRecencyOrder`、`DirectTargetBookTest.threeDifferentTargetsStayThreeInRecencyOrder` |
| 默认服务器删不掉 | 建议值可被「忽略」：`visibleSuggestion()` 按地址过滤，忽略状态落 `ignored_suggested_addr`；`Buttons.deleteIsIgnore` 让下拉上的「删除」对建议值变成「忽略」；用户真把这个地址存进列表时自动清掉忽略标记 | `ServerListModel.kt:190`、`:144`、`:178`；`MainActivity.kt:5270`–`5320`、`:4560` |
| 下拉只显示一条 | 同上（不是渲染问题，是数据只有一条）；新增用例钉住「16 条全在、顺序不变」 | `ServerListModelTest.dropdown_fullBookListsAllSixteen` |

占位提示留在 `hint` 上，**不再写成预填文本**：预填的文本用户会当成「已经填好了」——
直连端口那条注释（`MainActivity.kt:5457`）就是上次踩过这个坑留下的。

## pin 自动驾驶（用户 07:57 裁定）

来源优先级：**已保存 > 内置配置（签名 manifest 为同一地址签的 pin）> 首次连接确认**，实现集中在
`net/ServerPinPolicy.kt`（纯 Kotlin，10 条 JVM 用例）：

- `decide(savedPin, configPin)`：`ServerPinPolicy.kt:64`；
- 表单里不再有必填的 pin 输入框，折叠成「高级：手动指定服务端指纹」（`ServerPinPolicy.kt:44`）；
  收起时 `pinOnSave` 的规则是「地址没变就保留原 pin，地址变了取新地址的内置配置」（`:77`）；
- 没有内置配置的新地址：连接时弹一次「确认服务器身份」，显示分组指纹，确认后 `ServerBook.withConfirmedPin`
  落盘（`ServerBook.kt:198`）；**取消/超时 → 抛 `FirstUseDeclinedException`，握手中止、pin 不落盘**
  （`ServerPinPolicy.kt:97`、`MainActivity.kt:5868`、`:6146`），用户看到的是「已取消：没有确认这台服务器的身份」
  而不是「连接失败：SSLException」；
- 未确认的条目**可以选中**（否则首次确认永远走不到），列表里标「未确认身份（连接时确认）」
  （`ServerListModel.kt:34`、`:37`）。不变式：**没有确认过的身份，一个会话都不会建**。

## 改坏 → 红 → 还原 → 绿（五个 mutation，同一批 67 条用例）

一次性把五处改回旧行为，跑同一组 5 个测试类：

```
./gradlew :app:testDebugUnitTest --rerun-tasks --init-script <build-root.gradle> \
  --tests "com.nycdesk.app.view.FormDefaultsTest" --tests "com.nycdesk.app.net.ServerListModelTest" \
  --tests "com.nycdesk.app.net.ServerBookTest" --tests "com.nycdesk.app.net.DirectTargetBookTest" \
  --tests "com.nycdesk.app.net.ServerPinPolicyTest"
```

改坏（4 个文件，备份在 `~/.capy/work/NYCD-186fix/backup/`）：

1. `ServerListModel`：`val live = (listOfNotNull(suggestion) + saved).take(1)`（下拉只渲染一条）；
2. `ServerBook.upsert`：`return Book(listOf(merged), merged.addr)`（添加即覆盖）；
3. `ServerListModel`：`deleteEnabled = savedCurrent != null` + `deleteIsIgnore = false`（建议值删不掉）；
4. `FormDefaults`：新建返回 `100.27.204.28:8443` / `192.168.1.10:7812`（旧预填）；
5. `ServerPinPolicy.decide`：把 `configPin != null` 分支写成 `configPin == null`（内置配置不再自动带 pin）。

结果：`67 tests completed, 17 failed`，且失败全部落在被改坏的那五处：

- ① `ServerListModelTest.dropdownListsEverySavedServer`、`dropdown_fullBookListsAllSixteen`；
- ② `ServerBookTest.threeDifferentAddressesStayThreeInRecencyOrder`、`upsertMovesRecentlyUsedToFront`、
  `editChangesAddressNameAndPinInPlace`、`selectOnlyExistingEntries`、`capDropsLeastRecentlyUsed`、
  `withPinWritesOnlyTheHandshakedEntry`、`removeSelectedFallsBackToFirst`；
- ③ `ServerBookTest.deleteOnAnUnsavedSuggestionMeansIgnore`、`ServerListModelTest.dropdown_editAndDeleteNeedASelectedSavedServer`；
- ④ `FormDefaultsTest.newServerFormIsCompletelyBlank`、`newDirectFormIsCompletelyBlank`、`theOldPrefillIsWhatCollapsedTheList`；
- ⑤ `ServerPinPolicyTest.configAddressGetsItsPinWithoutAsking`、`unknownAddressNeedsFirstUseConfirmationAndHasNoIdentityYet`。

把四个备份文件原样拷回，同一条命令：`BUILD SUCCESSFUL`，同一组用例 **67 条全过**（XML 统计：DirectTargetBookTest 17、
ServerBookTest 21、ServerListModelTest 14、ServerPinPolicyTest 10、FormDefaultsTest 5）。

## 全量验证（这棵树，不是合并后）

| 命令 | 结果 |
| --- | --- |
| `:app:testDebugUnitTest --rerun-tasks` | **1149 通过 / 0 失败 / 3 跳过**（121 个类；合并批次基线 1128/0/3，+21 条都是本轮新增） |
| `:app:assembleDebug` | BUILD SUCCESSFUL，`D:/CapyData/build/nycd186fix/gradle/_app/outputs/apk/debug/app-debug.apk`，sha256 前 16 = `dc711336af799d76`；解包 dex 能查到本轮新文案（「高级：手动指定服务端指纹」「确认服务器身份」「未确认身份」「删除 = 忽略」）——证明打出来的不是旧包 |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=25, messages=55, errors=34） |

门禁逐条：`dup` 0.014441（cap 21375，headroom **796**，digest `60481c607930`，ratchet `stale`：
与基线 `5544123ac92b` 不可比——代码变了，按规矩**不动基线、不抬阈值**，留给合并者在本批合入后
`--update-baseline`；比例与绝对上限两侧都过）、`boundary` 0 违规（`apps/android/app/src/main` 12711 LOC < 15000）、
`common_sync` missing=0 stale=0、`contract` checks=29 schema_rev=25、`scancode` 102×5 端、`secret` leaks=0、
`trustpin` 0 违规、`authgate` unlisted=0 evidence=16/16、`metrics` reuse=0.7102、`rules_guard` changed/added/removed 全 0。

## 追加：取消确认必须中止握手且不落盘（Captain 08:18 的硬约束）

原来这条约束生活在 TLS 回调里，JVM 用例碰不到（无 instrumentation 就永远是「流程上对」）。改法是把它抽成
**唯一实现** `ServerPinPolicy.firstUse(confirmed, remember)`（[ServerPinPolicy.kt:88](apps/android/app/src/main/java/com/nycdesk/app/net/ServerPinPolicy.kt:98)）：
`confirmed == false` → 抛 `FirstUseDeclinedException`（调用方的 Tofu 回调直接把异常抛出去 → `SignalingTls` 中止握手）；
`confirmed == true` → **先** `remember()` 落盘，才放行。`MainActivity` 的 Tofu 分支只调它（`MainActivity.kt:5870`），
不再自己写 if。

两条断言（`ServerPinPolicyTest` 12 条里的 2 条）：

- `decliningFirstUseAbortsTheHandshakeWithoutPersistingAnything`：取消 → 抛 `TLS_FIRST_USE_DECLINED`，且 `remember` **一次都没被调用**；
- `confirmingFirstUsePersistsTheIdentityBeforeTheHandshakeContinues`：确认 → `remember` 先于握手继续。

改坏→红：把 `firstUse` 的 `if (!confirmed) throw ...` 删掉（变成无条件 `remember()`），
`--tests com.nycdesk.app.net.ServerPinPolicyTest` → `12 tests completed, 1 failed`，红的正是
`decliningFirstUseAbortsTheHandshakeWithoutPersistingAnything`；还原后全量 **1149/0/3**。
「确认前不落盘」这条从此不是流程约定，是一条会红的断言。

## 三问

三问：必须=是；客户需要=是；缺了达不到要求=是

逐条：这四条都是用户点了会立刻看到错的行为（数据被覆盖、删不掉的东西、预填导致的误连），
不是增强而是修复；pin 自动驾驶是用户明令「不许用户敲十六进制」而必须存在的身份校验，
没有它要么回到手填、要么静默信任 —— 两者都不可接受。本轮**删除**的东西只有一处代码：
`ServerListModel.refusal()` / `PIN_MISSING_REFUSAL`（那套文案在条目可选之后已经是假话，留着会误导维护者），
并把 `Decision.selectable` 改名为 `identityKnown`（原名在「未确认也可选」之后是反向的）。

## 没做到 / 未验证

- **首次确认的 TLS 探测 + 弹窗本身没有 JVM 用例覆盖**（无 instrumentation）：`buildTrust` 的 Tofu 分支只做了模型级测试。
  真机三步验法见下，状态 `DEFERRED`。
- **没有在真机上点过**（用户 2026-12-04 明令默认不碰手机）。APK 路径与 sha 在上表，由用户自己安装。
- 首次确认弹窗用 `CountDownLatch` 把 TLS 回调线程等 2 分钟（`MainActivity.kt:5143`）。超时按「取消」处理，不会静默放行。

### 真机三步验法（DEFERRED）

1. 装 `app-debug.apk`，加一条**从没连过**的信令服务器（地址随便，pin 留空）→ 点连接；
   期望：弹「确认服务器身份」，指纹分组显示；点「取消」→ 提示「已取消：没有确认这台服务器的身份」，
   列表里这台仍带「未确认身份（连接时确认）」。
2. 再连一次、点「确认」→ 连接继续；返回列表，这台变成「已固定服务端身份」。
3. 杀掉进程重开 → 仍是「已固定服务端身份」，再连**不再弹框**（pin 已落盘）。

## 收尾

- 分支 `fix/NYCD-186-dropdown-bugs`，本地提交，**未 push**（用户 2026-11-26 明令暂不同步 GitHub）。
- 临时脚本（`patchA/B/C/D.py`、`apkcheck.py`）在 `~/.capy/work/NYCD-186fix/`，不在仓库里；worktree 收尾删除，分支保留。
- 门禁：10/10，数字见上（同一次运行）。`reports/stage-b-metrics.md` 被 metrics 门禁重写后已还原，提交里不含它。

## 一个被门禁抓到的自己的错（记下来）

「忽略建议值」的确认框正文一开始写了 `（signaling.json）`，`boundary` 门禁的 rule3（平台层不得出现
`json` 字样）当场判红（`MainActivity.kt:5283`）。改成「随包或运维下发的端点配置」后 0 违规。
这不是门禁太严：平台层感知配置文件名，正是它要挡的那类耦合。
