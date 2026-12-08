# NYCD-175 Android 服务器列表：从「藏着能用」到「看得见、管得动」

## Outcome

**分支 `feat/NYCD-175-server-list-ui`，从 main `252b1151` 起，代码 head `1a05a5f8`，未 push、未开 PR。**

Android 主控端的信令服务器列表现在在连接页上就能看见，并且每一台都管得动：

- 服务器一行写 **`<当前服务器> · N 台 ▾`**（不再只显示一台）；表空且没有建议值时写
  「还没有保存的服务器 —— 点这里添加」，不再是一块空白按钮。
- 点开是一个逐行列表：每台一行，带 **✓ 当前项**、相对时间或最近使用次序、以及这一行自己的
  **「改名」「删除」**；底部是「＋ 添加服务器…」。删除任意一台都行，删当前项会自动落到下一台
  （表头 = 最近使用），删空则回到建议值状态。
- 端点配置给的建议值不在表里时，连接页行内直接给 **「保存这台」**，一次点击入库并选中；
  列表里也有一行同样的「保存这台」。
- 从 `码@主机:端口` 认出服务器并入库时，界面给一行绿色反馈 **「已加入服务器列表：host:port」**；
  添加/改名/删除也各有对应反馈（以前这些只在 `contentDescription` 里，眼睛看不到）。
- 「这一屏该渲染什么」抽成纯函数 `ServerListModel`（零 `android.*`），Activity 只执行结论；
  `ServerBook` 补了改名（含同地址合并）与「最近使用时间」，上限 16 台的行为沿用原实现。

测试：Android 单测 **1050 通过 / 0 失败 / 3 跳过**（108 个测试类），基线 **1038 / 0 / 3**
（107 类，main `252b1151` 的独立 worktree 实测）。门禁 **10/10**、`--selftest` **44/44**，
dup **20398 / cap 20638 / headroom 240**（与基线同 dup 值，未刷新 baseline）。

## 根因

能力早就在存储层：`ServerBook` 从第一天就是「一张表 + 一个选中项」（`MAX_SERVERS = 16`、
选中存 `host:port`、按最近使用前移、坏条目逐条跳过），`MainActivity` 的 `loadServerBook/selectServer`
也一直在用多台表。用户看到的却是「只有一个服务器」，因为**呈现层把一张表压成了一台**：

1. `renderServerRow()` 只把「当前选中这台或建议值」写进一个 `TextView`，数量只出现在
   `contentDescription` 里（无障碍读得到、眼睛看不到），界面上没有任何「还有别的」的暗示。
2. 多台列表藏在一个 `setItems` 对话框里；`removable` 只等于当前选中项，于是**只有当前这台删得掉**，
   其余几台看得见、动不了；不能改名。
3. 端点配置给的建议值不在表里，也没给一键入库的入口——用户得走一遍「添加一台」才会保存。
4. 没有任何可见的入库反馈；粘贴 `码@主机:端口` 之后界面还是原来那行。

为什么以前的修法没碰到它：NYCD-161 重排 IA 时服务器被当成**一个字段**（一行 label + 一个按钮），
而它实际是**一张表**；`ServerBook` 只有存储语义、没有面向界面的纯函数，于是「列表里显示什么、
删掉之后落到哪台」这些判断只能写在 Activity 的对话框回调里，JVM 单测碰不到，手点也不会去点
「删非当前项」。这次把结论抽出来后，这些分支第一次有了断言。

## 改了什么（`文件:行号`）

| 文件 | 内容 |
|---|---|
| `apps/android/app/src/main/java/com/nycdesk/app/net/ServerListModel.kt:13` | 新纯函数：`build(book, suggested, now)` → 每行 `Row(addr/title/subtitle/isCurrent/canDelete/canRename/canSaveSuggested)` + 行头文案 + 保存台数 + 空状态（`:64`）；相对时间 `ago`（`:129`）与「次序」兜底 `subtitle`（`:116`） |
| `.../net/ServerBook.kt:40` | `Book` 增加 `usedAt`（每台最近使用时间，旧 JSON 读不到就是空） |
| `.../net/ServerBook.kt:99` | `upsert(book, server, now)` 记录时间；满 16 台丢表尾并清掉它的时间 |
| `.../net/ServerBook.kt:131` | 新增 `rename(from, to)`：位置跟着这一行走、选中项跟到新地址、同地址合并（不留下两条删不掉的同 addr 记录） |
| `.../MainActivity.kt:1328` | 连接页服务器行右侧「保存这台」（建议值未入库时可见） |
| `.../MainActivity.kt:1351` | 绿色反馈行 `serverNotice` |
| `.../MainActivity.kt:4701` | `renderServerRow()` 改为渲染 `ServerListModel.build(...).header`，并把「可保存建议值」变成按钮可见性 |
| `.../MainActivity.kt:4763` | `showServerDialog()` 改成逐行列表：`:4786` 每行文案 + 三个动作（保存建议值 / 改名 / 删除），`:4831` 行内按钮，`:4851` 「＋ 添加服务器…」 |
| `.../MainActivity.kt:4861` | 改名对话框：校验复用 `ConnectCode.parseServerText` → `EndpointConfig.validate` |
| `.../MainActivity.kt:4569` | 粘贴 `码@主机:端口` 时，只有**真的新入库**才提示「已加入服务器列表：…」 |
| `apps/android/app/src/test/java/.../net/ServerBookTest.kt:112` | 改名（位置/选中/合并）、`usedAt` 落盘往返与跟随改名/删除 |
| `.../ServerBookTest.kt:145` | 同文件的 `ServerListModelTest`：多台排序与勾选、删非当前、删当前落到下一台、空状态、建议值在/不在表、16 台、时间文案（`:158`–`:251`） |

**没有动**：`apps/desktop_ui`（归 NYCD-174）、协议/schema、生成物、`STATUS.md`、文档正文。
`ServerBook.decode` 的坏条目跳过、选中项存地址而不是下标等既有语义未改。

## 测试

### 基线与最终

| 树 | 命令 | 结果 |
|---|---|---|
| 基线：`C:/tmp/nycd175-base`，detached `252b1151`（干净 worktree） | `./gradlew :app:testDebugUnitTest --rerun-tasks` | **1038 通过 / 0 失败 / 3 跳过**，107 类 |
| 本分支 head（报告提交之前的代码树） | 同上 | **1050 通过 / 0 失败 / 3 跳过**，108 类 |

净增 12 条：`ServerBookTest` +3、`ServerListModelTest` +9。两个类同在一个文件里，
因为**新开一个测试文件会再把 import 块抄一遍**（实测新增 46+41 dup token，headroom 112）；
合并后 dup 回到基线的 20398（见下）。

### 先红后绿：7 条变异都真的红过

脚本：备份源码 → 改一处结论 → 只跑对应用例 → 收集失败原文 → 还原（`handoffs/NYCD-175/mutate.sh`）。
原文（完整日志 `handoffs/NYCD-175/mutation-red.log`）：

| 变异 | 改错的东西 | 红在哪（原文） |
|---|---|---|
| `list_marker` | 勾选改成「第一行就是当前项」 | `ServerListModelTest.manyServers_...`：`AssertionError: 选中项只有一行 expected:<[false, true, false]> but was:<[true, false, false]>` |
| `remove_any` | 删除退回旧行为（只删当前项） | `deleteOther_keepsCurrentSelection`：`expected:<[100.27.204.28:8443, nyc.example.com:8443]> but was:<[... , 10.0.0.5:9443]>` |
| `remove_current_fallback` | 删当前项后落到表尾 | `deleteCurrent_fallsBackToNextMostRecent`：`ComparisonFailure: 删当前项要落到下一台（表头 = 最近使用） expected:<[nyc.example.com:8]443> but was:<[10.0.0.5:9]443>` |
| `suggestion_row` | 建议值一律当作已在表里 | `suggestionNotSaved_isItsOwnRowWithSaveAction`：`AssertionError: 有建议值就不算空状态` |
| `cap` | 满 16 台仍允许第 17 台 | `fullBook_listsAllSixteen`：`AssertionError: expected:<16> but was:<17>` |
| `empty_text` | 空状态文案置空 | `emptyBookWithoutSuggestion_offersAnAction`：`AssertionError: 空状态必须是一个能照做的动作` |
| `rename` | 改名不替换地址 | `renameMovesAddressInPlaceAndKeepsSelection`：`AssertionError: 位置跟着这一行走，不重新排到表头 expected:<[nyc2.example.com:9443, 127.0.0.1:9443]> but was:<[nyc.example.com:8443, 127.0.0.1:9443]>` |

## 界面实测（模拟器，不是真机）

Android 14 模拟器（`system-images;android-34;google_apis;x86_64`，AVD `nycd175`，headless，
**已 `avdmanager delete avd`**，没碰任何真机；期间连接的 `adb-VSXGGARSRC6DJNJR…` 真机只出现在
`adb devices` 里，未执行任何命令）。装的是本分支 `:app:assembleDebug` 产物，
`app-debug.apk` sha256 `d8a59ab9510ae7219960317b80428fe79d0ed188f99dbccb4c6f9e2d24d4e498`
（之后只改过测试文件，产品代码未变）。

| 截图（drive `renders/NYCD-175/`） | 事实（`uiautomator dump` 逐节点核对，非「看着像」） |
|---|---|
| `01-三台服务器列表.png` | 标题「服务器（已保存 3 台）」；三行 `✓ 10.1.0.3:8443` / `10.1.0.2:8443` / `10.1.0.1:8443`，副标题 `当前使用 · 刚刚` / `刚刚` / `1 分钟前`，每行都有「改名」「删除」；底部「＋ 添加服务器…」 |
| `02-空状态.png` | 表空且无建议值（故意写入损坏的 `files/endpoint.json`，让端点解析失败）→ 服务器行文案为「还没有保存的服务器 —— 点这里添加」，`contentDescription` 同时报「已保存 0 台」 |
| `03-粘贴后已加入.png` | `am start … --es connect "ABCD-2345@10.1.0.2:8443" --ez auto_connect true` 之后：行头 `10.1.0.2:8443 · 2 台 ▾`，下方绿色「已加入服务器列表：10.1.0.2:8443」 |
| `04-建议值一键保存.png`（追加） | 清空后只剩内置建议值：行头 `100.27.204.28:8443（建议） · 点这里保存`，右侧有「保存这台」 |

模拟器上还实际点过（不只看渲染）：

- 点「保存这台」：`server_book` 从空变成 `{"servers":[{"host":"100.27.204.28","port":8443}],"selected":"100.27.204.28:8443","used":{…}}`，绿字「已保存：100.27.204.28:8443」。
- 点「改名」把地址改成 `10.9.9.9:8443`：界面「已重命名：100.27.204.28:8443 → 10.9.9.9:8443」；
  `server_book` 的 `servers`/`selected` 都是新地址，`used` 的时间戳跟着搬到新键。
- 点「删除」删掉当前这唯一一台：`{"servers":[],"selected":null,"used":{}}`，界面回到建议值状态并写
  「已删除 10.9.9.9:8443；当前：100.27.204.28:8443（建议）」。
- 从零加第二台：`保存这台` → 服务器行 → 「＋ 添加服务器…」→ 输入 `10.2.0.1:8443` → 保存；
  结果 `servers` 两台、当前项是新加的，绿字「已加入服务器列表：10.2.0.1:8443」。

## 被控端那条路（只记录，本批未实现）

Android 的「被控端（允许别人控制我）」**今天没有任何实现**：`ConnectScreen.Capability.ANDROID`
的 `controlledDirect/controlledSignaling` 都是 `false`（`view/ConnectScreen.kt:79`/`:83`），
`showRole(CONTROLLED)` 只显示「本端暂不支持」的说明，没有输入字段，也没有服务器/端口列表。
所以**不存在同类「藏在对话框里」的问题**——没有可藏的界面。等被控端真正实现时，
如果它需要「本机注册到哪台信令服务器」，应直接复用 `ServerListModel` 的「选择 + 建议值」形态，
不要再造一个只显示当前值的单按钮。桌面被控端的服务器字段不在本线程范围（归 NYCD-174 同期文件，未动）。

## 未做 / 边界

- 没 push、没开 PR；分支只在本地。文档正文（`docs/ui-ia.md` 等）未改，语义以本报告与代码注释为准。
- 桌面端（`apps/desktop_ui`）的服务器列表形态未变，归 NYCD-174 同期。
- 服务器表的「最近使用时间」只记录从本版本起发生的添加/选中；旧记录没有时间时显示次序（`最近使用` / `最近使用次序 #N`），不编造时间。
- 没有给删除加二次确认：删一台服务器的代价是「再输一次地址」，而确认框会让「删非当前项」多一次点击；
  误删的补救路径是「＋ 添加服务器…」（预填当前地址）。如果用户反馈误删，再加确认。
- 真机没点过，下面是三步验法（`DEFERRED`）。

## 真机三步验法（`DEFERRED`）

用本分支 `:app:assembleDebug` 的 APK，由用户自己 `adb install -r`（不 uninstall）。

1. **从零加第二台**：连接页「信令服务器」→ 点服务器行 → 「＋ 添加服务器…」→ 输入 `10.2.0.1:8443` →
   保存。预期：行头变 `… · 2 台 ▾`，下方绿字「已加入服务器列表：10.2.0.1:8443」；杀进程重开，两台还在。
2. **删任意一台 / 删当前项**：打开列表 → 对**非当前**那行点「删除」→ 当前项的 ✓ 不动、行头仍是原来那台；
   再对**当前**那行点「删除」→ ✓ 落到下一台（表头 = 最近使用），高级区地址/端口跟着换；
   把最后一台删掉 → 行头回到 `…（建议） · 点这里保存`，右侧出现「保存这台」。
3. **改名与建议值**：点「改名」把 `host:port` 改成另一个合法地址 → 列表与重启后的选中项都指向新地址；
   删空后点一次「保存这台」→ 建议值变成已保存的 1 台（绿字「已保存：…」）。

## 数字

- Android：`cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks` →
  **1050 / 0 / 3**（108 类）。基线 `252b1151` 独立 worktree：**1038 / 0 / 3**（107 类）。
- 门禁：`python tools/ci/runall.py` → **10/10 PASS**；`python tools/ci/runall.py --selftest` → **44/44**。
- dup：`dup=20398 / cap=20638 / headroom=240`（1.48%，input_digest `72dc87d6e9a4…`）。
  与基线 `dup_tokens=20398` 相同；**未执行 `--update-baseline`**（Captain 要求不刷基线）。
  门禁因此会打 `ratchet[stale]`（input_digest 变了），这是预期的、不是失败。

## 最后一行

**从零添加第二台服务器：3 次点击（服务器行 → 「＋ 添加服务器…」→ 保存）+ 一次地址输入；
如果第二台就是端点配置的建议值，只要 1 次点击（「保存这台」）。**
