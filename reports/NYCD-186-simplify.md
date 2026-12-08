# NYCD-186 简化批次：直连地址/端口输入框、主控页「详情」卡、设置「启动」段

分支 `fix/NYCD-186-android-simplify`，叠在 `dd6a3467`（上一批修复）上，只动 `apps/android/`。**未 push、未开 PR。**

## 三问（用户 2026-12-08 明令，逐条）

- 直连的「被控端地址」「端口」两个输入框：**必须=否；客户需要=否；缺了达不到要求=否** → 删。
- 主控页「详情（pin、端点与诊断）」卡：**必须=否；客户需要=否；缺了达不到要求=否** → 删（原样搬进「连接日志」的两条诊断不算删掉能力，见下）。
- 设置「启动」段：**必须=否；客户需要=否；缺了达不到要求=否** → 删。
- 附带一处**搬迁**而不是删除：界面预览（模拟）：必须=是（联调/验收唯一入口）；客户需要=否；缺了达不到要求=否
  —— 能力删了就没了，所以只挪位置（主控页 → 设置 → 诊断）。

## 一个被推翻的前提

用户原话是「信令服务器模式和直连模式的详情（pin、端点与诊断）卡片**如果重复**可以删除」。
读代码后发现：**主控页只有一张共享的详情卡，不是两个模式各一份**（`MainActivity.buildControllerPage` 里唯一的
`ui.collapsible("详情（pin、端点与诊断）")`，两段共用）。所以「重复」不在卡与卡之间，而在**这张卡的每一行与别处**：

| 卡里的行 | 别处已经能看到的 | 结论 |
| --- | --- | --- |
| 「连接方式：直连 · 对端：x」 | 上面的分段控件 + 被控端下拉 | 重复，删 |
| 端点配置来源 / 本次身份 | 只有这里（诊断用） | 搬进连接日志 |
| 会话 pin：未填写/已填写 | 设置 → 安全与身份 那个输入框本身就是值 | 重复，删 |
| 「记住 N 台被控端 + 上次失败原文」 | 数量没人别处说、失败原文只有这里 | 失败原文搬进连接日志；数量删（「清除直连身份」的 Toast 会报数） |
| 界面预览（模拟） | 只有这里 | 搬到设置 → 诊断 |
| TLS 一句说明 | 与「会话通道缺少身份不降级」同义，设置在别处也有 | 删 |

## 改了什么

1. **直连目标只来自下拉**（`MainActivity.kt`）
   - 删掉 `directHostInput` / `directPortInput` 两个字段及其构造、intent 预填、删除目标的清空逻辑。
   - `attemptDirectConnect` 改取 `directBook.selectedTarget()?.asTarget()`；取不到时按 `DirectTargetListModel.NEED_SAVED/NEED_SELECTED` 报错。
   - 「连接」按钮：`directMissingReason == null` 才可点，灰掉时 `modeTagline` 写明「先点「添加」存一台被控端 / 先在下拉里选一台」。
   - 下拉提示改口：`DirectTargetListModel`「选中的那台就是连接目标」（原来是「选中会填入下面的地址与端口」）。
   - 自动化入口 `--es direct_host/--ei direct_port` 仍然有效：现在把地址**存进列表并选中**，不再填进框里。
   - 被控端页那句提示跟着改（原来让人「填到主控端的被控端地址里」，那个字段已经没了）。
2. **详情卡整张删除**：`detailSection`/`advancedBox`/`detailRoute`/`endpointInfo`/`sessionPinStatus`/`directIdentityInfo`/`renderDirectIdentityInfo`、
   折叠状态持久化（`advanced_open` 键与 `loadAdvancedOpen`/`setAdvancedOpen`）全部移除；
   两条独家诊断改写成日志行：`note("端点：<来源 · 本次身份 · 地址>")`（连接开始时）、`note("直连失败详情：<原文>")`（直连失败时）。
   界面预览搬到 设置 → 诊断 行内（`ui.action("界面预览")`）。
3. **设置「启动」段删除**：`SettingsCatalog.STARTUP`、`GENERAL_STARTUP`（`general_startup`）与其行一起删；
   通用组现在是 安全与身份 / 媒体支持 / 远程解锁服务 / 外观与操作 / 诊断 / 关于。它本来只有一句自述
   （「打开后停在角色选择页；Android 端没有开机自启与托盘」），没有开关、没有 prefs 键、没有别处读它。

## 「旧控件/旧键不存在」的断言 + 改坏→红

`ControllerPageTest`（新建，读 View 源码）与 `SettingsCatalogTest`（扩展）：

- `directConnectHasNoAddressOrPortInputsLeft`：没有 `directHostInput`/`directPortInput`；**并且**目标准备来自 `directBook.selectedTarget()?.asTarget()`、灰按钮理由用的是 `NEED_SELECTED`。
- `theDetailCardIsGoneAndItsDiagnosticsMovedIntoTheConnectLog`：没有 `ui.collapsible("详情`、没有 `advancedBox`、没有 `KEY_ADVANCED_OPEN`、没有 `renderDirectIdentityInfo`；**并且** `note("直连失败详情：`、`note("端点：`、`ui.action("界面预览")` 都在。
- `startupSectionIsGoneBecauseAndroidHasNoAutostart`：`SettingsCatalog.item("general_startup")` 为 null、「启动」不在 `GENERAL_SECTIONS`、整份清单里也没有它。
  同时把 `onlyTheGeneralGroupSurvives` 的期望节列表改成删掉「启动」后的六个。

改坏→红：把 `MainActivity.kt` 与 `SettingsCatalog.kt` **整体退回旧版**（真实旧代码，不是塞注释），跑这组用例：
`12 tests completed, 4 failed` —— `directConnectHasNoAddressOrPortInputsLeft`、`theDetailCardIsGoneAndItsDiagnosticsMovedIntoTheConnectLog`、
`startupSectionIsGoneBecauseAndroidHasNoAutostart`、`onlyTheGeneralGroupSurvives`。恢复后全绿。

## 全量验证

| 命令 | 结果 |
| --- | --- |
| `:app:testDebugUnitTest --rerun-tasks` | **1152 通过 / 0 失败 / 3 跳过**（122 个类；上一批基线 1149/0/3，+3 都是本轮新增） |
| `:app:assembleDebug` | BUILD SUCCESSFUL，sha256 前 16 **`bf99371ae89dfd22`**；解包 dex：`详情（pin、端点与诊断）` 不在包里，「界面预览」「端点：」「直连失败详情：」「已保存的被控端」「选中的那台就是连接目标」都在。（两条仍在包里但**与本次删除无关**：`被控端地址` 是「添加/编辑被控端」对话框的字段名、`会话 pin：` 是两句 Toast —— 都没删。） |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| `python protocol/codegen/gen.py --check` | 12 file(s) up to date（schema_rev=25） |

门禁数字：`dup` 0.014446 / cap 21368 / headroom **789** / digest `911b4f529b49`（ratchet `stale`：与基线不可比，代码变了；按规矩不动基线、不抬阈值）；
`boundary` 0 违规（`apps/android/app/src/main` 12613 LOC，比上一批 12711 少 98 行 —— 这一批是净删）。
改动规模（`git diff --numstat`）：`MainActivity.kt` +58/−157，`SettingsCatalog.kt` +2/−9，`DirectTargetListModel.kt` +1/−1，`SettingsCatalogTest` +12/−1，`DirectTargetBookTest` +1/−1，新增 `ControllerPageTest`（2 条）。净删 99 行代码。

## 没做到 / 需要别人接手

- **`docs/ui-ia.md` §3.4 已经和代码不符**（还写着「详情默认收起，展开状态跨启动记住（沿用 `advanced_open` 偏好）」）。
  该文件在 `apps/android/` 之外，按本轮边界没动，需要文档线程或 Captain 发话改。
  （另：`docs/ui-ia.md:100` 那句「技术异常只进日志与『详情』」也要跟着改成「只进日志」。）
- **真机未验**：`DEFERRED`。三条删除都能在 JVM 层断言源代码，但「点起来长什么样」只能上机：
  ① 直连页只有下拉 + 配对码，没选中时「连接」灰、下面一行写着「先选一台被控端」；
  ② 主控页没有「详情」卡；连接一次后「连接日志」里多出「端点：…」，直连失败时多出一行「直连失败详情：…」；
  ③ 设置 → 通用 第一段就是「安全与身份」，全页没有「启动」两个字；诊断行右侧有「界面预览」。
- `ConnectScreen.fieldsFor(CONTROLLER, DIRECT)` 那张跨端字段表**故意没改**（它同时描述桌面端，桌面还没同步删输入框）；
  也就是说表里仍列着 `PEER_ADDRESS/PEER_PORT`，而 Android 已经不渲染它们。桌面同步那批一起改这张表。
