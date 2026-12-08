# NYCD-186 Android 主控页改下拉选择 + 设置页收口

分支 `feat/NYCD-186-android-dropdowns`，从 `main@bd53b7fe` 起，**只动 `apps/android/`**。
本批合并了用户在同一轮追加的四条指令（同一个提交里）：

1. 设置页清掉信令服务器 / 被控端 / 主控端三张卡，连接历史搬到角色页；
2. 设备信息卡从主控页与被控页移到设置页；
3. 顶栏日志按钮删除，日志盒加清除 + 查看全部；
4. 设置 → 通用加媒体支持两开关，被控页只读。

## 结论（先看这一段）

- 主控页「信令服务器」与「直连」都变成**下拉 + 添加/编辑/删除**，两块共用同一个组件
  `view/DropdownPicker.kt`。缺 pin 的信令服务器在下拉里可见、灰显、带「缺 pin，不能使用」后缀，
  选中时给 `ServerListModel.PIN_MISSING_REFUSAL` 原文并**把选择器拨回当前项**；缺 pin 的条目仍然能编辑补 pin。
- 判据全部在纯 Kotlin：`ServerListModel.dropdown`、`DirectTargetListModel.build`、
  `ConnectionHistoryModel`、`DeviceInfoModel`、`MediaConsent`、`LogBoxActions`。`MainActivity` 只执行结论。
- 设置页只剩「通用」：第一张卡是设备信息（设备 ID / 指纹点击复制，身份状态只读），
  其后 启动 / 安全与身份 / 媒体支持 / 远程解锁服务 / 外观与操作 / 诊断 / 关于。
- 直连目标与连接历史都有落盘（`direct_targets` / `connection_history`），上限 16 / 50，坏数据当空表。
- 连接成功与失败都记一条历史（只记 目标 / 方式 / 时间 / 结果，不记配对码与 pin）。

## 两条「任务前提与代码不符」（如实写）

1. **被控端页原本没有「媒体授权卡」。** 任务书写「被控端页那张媒体授权卡改成只读状态」，但 Android
   被控端整端未实现，NYCD-185 的结论就是「不做媒体授权卡：没有对应的权限可授」，代码里也确实没有。
   处理：在设置 → 通用新建两个开关（唯一可编辑处），在被控端页新建一块**只读**状态 + 「在设置里改」。
2. **`settings_controlled_card` / `settings_controller_card` / `settings_signaling_card` 三个 id 从未存在过。**
   设置页由 `SettingsCatalog` 的数据驱动，从来没有这三个 id。处理：把这三条写进
   `SettingsCatalog.REMOVED_DUPLICATES`（值为「被控端页」/「主控页」/「主控页的信令服务器下拉」），
   由 `SettingsCatalogTest.roleCardsAreGoneNotFoldedNotGreyedOut` 断言 `item(id) == null`，
   再加源码形状断言（见下）——这样「谁把卡加回来」会红。

另：用户列的通用小节只写了「启动 / 安全与身份 / 诊断 / 关于」，但「远程解锁服务」「外观与操作」
（屏幕方向、滚轮灵敏度）是真实可用的设置，删掉就是丢功能且没有替代位置，所以保留。这是本批的一个判断，
写在偏差里而不是偷偷做掉。

## 根因

- **为什么会有重复**：NYCD-185 把「连接页详情」「设置 → 信令服务器卡」「主控页折叠列表」三处都做成
  可改同一份数据，两处管理入口意味着删完之后另一处还是旧行，而界面没有任何提示说它们同源。
  角色卡同理：设置里那三张卡念的是角色页已经说过的只读信息。
  → 本批把「编辑处」收敛：信令/直连/历史/媒体授权各只有一处可改，其余位置只念状态。
- **为什么旧下拉不是一个控件**：NYCD-185 报告里写「平台 View 没有下拉组件」，所以做成一列可点的行。
  这个判断在平台层面不成立（`android.widget.Spinner` 一直在），而且用户明确要下拉。
  本批用平台 `Spinner`（不新增依赖），在适配器里灰显不可选项。

## 做了什么（文件:行号）

### 1. 下拉组件（信令 / 直连各用一次）

- `view/DropdownPicker.kt:25`：`Spinner` + 一行说明 + 添加/编辑/删除三个按钮。
  - `:96 render(items, selectedIndex, hint, editEnabled, deleteEnabled)`：界面只摆模型结论；
    按钮不可用时 `alpha=0.5` 并禁用，原因由 `hint` 说明。
  - 灰显在 `OptionAdapter.getView/getDropDownView`：颜色 + 透明度，文字不改（仍然读得出是哪台、缺什么）。
  - 选中回调用 `lastRendered` 去重：程序性 `setSelection` 与同一位置的重复回调都不会被当成用户选择。
  - 合上的选择器后缀 `▾`（`ARROW`），否则 `bg_field` 的圆角框看不出能展开。
- `MainActivity.kt:1497`（信令）、`:1470`（直连）各构造一次。

### 2. 信令服务器下拉

- `net/ServerListModel.kt:78 ServerListModel.dropdown`：新增 `Option` / `Buttons` / `Dropdown`：
  - 标签 = `名称 · host:port`（无名时只写地址），缺 pin 追加 ` · 缺 pin，不能使用`；
  - 缺 pin 的项 `canSelect=false`，界面灰显；当前项是建议值（未保存）时算「当前」，但编辑/删除禁用；
  - 表空 → 一行 `EMPTY_TEXT` 占位；有表无选中 → 一行 `UNSELECTED_TEXT` 占位；
  - 编辑/删除只在「当前选中项是已保存服务器」时可用，原因在 `Buttons.editReason`。
  - 删掉了旧的 `build()` / `Row` / `Model` / `subtitle`（旧行列表模型，界面已不用；留着就是默认关闭的坏路径）。
- `MainActivity.kt:5120 renderServerRow`：渲染下拉 + 被控页那一行（同一份 `label`）。
- `MainActivity.kt` `pickServer(index)`：占位行不动；缺 pin → `PIN_MISSING_REFUSAL` Toast + 重新渲染拨回；
  建议值 → `saveSuggestedServer()`；否则 `ServerBook.select`。

### 3. 直连目标下拉 + 落盘

- `net/DirectTargetBook.kt:20`：`Entry(name?, host, port, last_used)` / `Book(targets, selected)`，
  - `:75 decode`：坏条目逐条跳过；认三种旧形态（`addr` 字符串 / `host+port` 两条字段 / 纯地址字符串列表），
    旧 `used` 时间表照读；整份 JSON 坏掉 → 空表（不抛）。
  - `:125 upsert`：MRU 前插、同地址合并（空名称表示「没说」）、满 16 丢表尾。
  - `:186 fromInput`：校验只走 `DirectAddress.combine`（端口 1–65535、host 非空、IPv6 方括号）。
- `net/DirectTargetListModel.kt`：下拉项 / 选中项 / 按钮可用性 / 空态与原因。
- `MainActivity.kt:5258 loadDirectBook`：第一次升级（prefs 里还没有 `direct_targets`）用
  `direct_pins` 里记住的地址迁一次，`selected=null`（不替用户选、不填连接框）；此后删光不会长回来。
- `MainActivity.kt:5358 showDirectTargetDialog`：添加/编辑三框 + 就地报错（校验失败不关对话框）。
- 连接成功写回：`MainActivity.kt` 直连 `Outcome.Connected` 分支 `rememberConnection(dir, SUCCESS)`；
  成功后 `startDirectConnect` 把端口写进 `default_port`（设置里那张卡的默认端口已删，改在主控页就地记）。

### 4. 连接历史

- `net/ConnectionHistory.kt:17`：`record(target, mode, result, at)` 剥掉 `码@地址` 里的码、空目标不记、
  上限 50、最新在前；`encode/decode` 只写 `target/mode/result/at`。
- `net/ConnectionHistory.kt:120 ConnectionHistoryModel`：`outbound` 行文案 `直连 · 3 分钟前 · 成功`；
  `inbound(entries, now, supported=false)` → 「本端暂不支持被控，暂无入站记录」且 `clearEnabled=false`。
- `MainActivity.kt:5413 rememberConnection`：直连成功/失败、信令成功/失败各一条（失败在 catch 里、成功在进会话前）。
- `MainActivity.kt:5421 renderConnectionHistory`：行列表 + 空态 + 清空按钮可用性；
  清空要二次确认（`confirmClearConnectionHistory`）。
- 被控页 `MainActivity.kt:1729`：入站历史卡用 `inbound(..., supported=false)`，**没有**清空按钮。

### 5. 设置页收口

- `view/SettingsCatalog.kt`：`Group` 只剩 `GENERAL`；删掉 `CONTROLLED_* / CONTROLLER_* / SERVERS_*`；
  新增 `GENERAL_DEVICE_INFO`（= `settings_device_info_card`）、`GENERAL_MEDIA_CAMERA/MICROPHONE`；
  `REMOVED_DUPLICATES` 记下三张角色卡与旧入口的去处。
- `MainActivity.kt:1765 buildSettingsPage`：设备信息卡（`:1782`）+ 通用卡；不再有被控端/主控端/信令服务器卡。
- `MainActivity.kt:5456 renderDeviceInfo`：两行可复制（`DeviceInfoModel.copy` 判定能不能复制），
  身份不可用时只写原因，不复制「不可用」。
- `MainActivity.kt:5491 mediaSwitchRow` / `:5512 renderMediaConsent`：开关写 prefs
  （`media_allow_camera` / `media_allow_microphone`），同一份值同时刷设置与
  `MainActivity.kt:1719` 被控页只读块。
- `view/MediaConsent.kt:16`：`stateText`（已允许/未允许）、关闭口径（「明确拒绝…不会一直转圈」）、
  生效时机（「改完要重启被控才生效」）。

### 6. 设备信息搬家

- 删掉主控页那张「本机设备 ID」卡与被控页那张同名卡（两处一字不差）。
- `view/DeviceInfoModel.kt:12`：设备 ID / 指纹 / 身份状态三行，判据（哪行可复制）只在这里；
  `:15 CARD_ID = "settings_device_info_card"`。
- `MainActivity.kt:5456` 渲染 + `applyDeviceIdentity()` 只调它，不再分两页写。

### 7. 日志入口

- 删掉顶栏那颗日志按钮（`buildTopBar` 里整条 `ui.action(AppShell.LOG_TITLE)` 移除）。
- `view/UiWidgets.kt:429` `Collapsible.addHeaderAction` / `:503` `LogBox.addHeaderAction`：
  动作加在展开箭头左侧，自己消费点击、不触发展开。
- `MainActivity.kt:1625/1626`、`:1746/1747`：两页日志盒各挂「查看全部」「清除」；
  清除走 `clearConnectLog()`（`:8349`），清完正文落 `ConnectLog.EMPTY`（空态）；
  按钮下的说明写清「只清界面缓冲，连接日志不写磁盘文件，也不上传」（`LogBoxActions.CLEAR_NOTE`）。
- 整页日志自己的「清空日志」改成同一个 `clearConnectLog()`，不再各写一遍。

### 8. 去重（dup 余量）

- 三份「落盘时间读取」（`readTime` / `legacyTimes`）抽成 `net/StoredTime.kt`，`ServerBook` /
  `DirectTargetBook` / `ConnectionHistory` 共用。dup 从 20981 回到 **20579**（cap 21328），
  headroom **350 → 749**。

## 断言与「我怎么让它红过」

新增/改写的用例（全部 JVM 直跑）：

| 文件 | 覆盖 |
|---|---|
| `net/DirectTargetBookTest.kt`（16） | MRU、上限 16、删当前项落到最近、编辑换址/合并、编码字段名、旧 host-port + 纯地址列表迁移、坏 JSON、IPv6 方括号、`fromInput` 端口越界/空 host |
| `net/DirectTargetListModelTest`（6） | 顺序/当前项、空态与禁用原因、选中即填入的说明、占位行位置 |
| `net/ServerListModelTest`（12，改写） | 下拉标签、缺 pin 可见不可选 + 拒绝原文、manifest pin 可选、按钮可用性、建议值算当前、删当前落到下一台、16 台上限、`refusal`/`ago` |
| `net/ConnectionHistoryTest`（7） | 最新在前、上限 50、编解码、**不含 pin/code 字段**、坏 mode/result 跳过、坏 JSON 当空表、`码@地址` 剥码 |
| `net/ConnectionHistoryModelTest`（5） | 行文案、空态、被控端未支持、清空按钮可用性、两页历史区块的源码形状 |
| `view/DeviceInfoModelTest`（5） | 卡片 id、两行值与复制回调（假 sink）、身份只读、不可用不复制、硬件/软件密钥措辞 |
| `view/LogBoxActionsTest`（4） | 顶栏无日志按钮（源码形状 `findsNothing` 的 JVM 等价）、两页各两个动作、清空落空态、说明口径 |
| `view/MediaConsentTest`（5） | 默认关闭、拒绝口径、只读行、开关只在设置（源码形状）、设置清单两行 |
| `view/SettingsCatalogTest`（9，改写） | 只剩通用、三张角色卡不存在、旧 id 不存在、设备信息只在设置 |

**先红后绿（真实观察到的红）**：

1. 先写用例、在旧实现上跑：`compileDebugUnitTestKotlin FAILED`，`Unresolved reference: DirectTargetBook /
   DirectTargetListModel / ServerListModel.dropdown` —— 新判据尚不存在（红）。
2. 首轮实现后 4 条红（都是真断言，不是编译）：
   - `ConnectionHistoryTest.encodedHistoryCarriesNoPairingCodeOrPin`：时间戳用了 2023 年，断言写的是 2025-12；
   - `DirectTargetBookTest.upsertMovesRecentlyUsedToFront`：`Entry` 相等还包括 `lastUsed`，比较时应比地址；
   - `DirectTargetBookTest.editChangesAddressInPlace`：夹具的 `selected` 指向另一个地址；
   - `ServerListModelTest.dropdown_suggestionIsCurrentButNotEditableUntilSaved`：建议值那条原因被
     「表空」分支抢先命中（实现顺序错）。改实现（把建议值判定前置），不是改断言。
3. 再跑 → 1128 / 0 / 3。

**NOT-PROVABLE（本轮没单独试红）**：上表里除上述 4 条之外的断言，首轮即绿，我没有逐条构造反例。
原因是这批的模型都是新文件、旧树上不存在（编译红），而且多处断言彼此约束（例如改 `MAX_TARGETS`
会让两条用例同时红）。按 CREW 要求如实标注，不写「已试红」。

## 验证

树：`feat/NYCD-186-android-dropdowns`（构建目录 `D:/CapyData/build/nycd186`，`--init-script` 重定向，未改仓库文件）。

- `./gradlew :app:testDebugUnitTest --rerun-tasks`：**1128 / 0 失败 / 3 skip**（基线 1082/0/3，+46）。
- `./gradlew :app:assembleDebug`：`BUILD SUCCESSFUL`；
  `app-debug.apk` sha256 = `1f8f71e73df987b664cc539a098370ce5d2d4819e91b3da0a549b868d9b311df`（前 16 位 `1f8f71e73df987b6`）。
- `python tools/ci/runall.py`：**10/10 PASS**；dup ratio 0.014473、dup/cap 20579/21328、
  **headroom 749**、`input_digest=314d1f150f11…`（ratchet 判 stale：基线是 `dc2bfd316dcf` 的旧树，
  按任务书**不动基线**，交下一批 / Captain 决定是否 `--update-baseline`）。
- `python tools/ci/runall.py --selftest`：**44/44**。
- `python protocol/codegen/gen.py --check`：`12 file(s) up to date (schema_rev=25, messages=55, errors=34)`。
- 跑门禁时 metrics 重写了 `reports/stage-b-metrics.md`，已 `git restore --source=HEAD` 还原。

## DEFERRED（真机三步验法）

按 CREW 2026-12-04 口径**不碰任何手机**（这条线程也没有模拟器）。用户自己验：

1. 装 `app-debug.apk` → 主控端页：信令分段应有一个带 `▾` 的下拉；点开能看到已保存服务器，
   缺 pin 的那台是灰色且带「缺 pin，不能使用」；点它会弹「这台服务器没有 pin，无法校验服务端身份，不能使用」
   并且下拉回到原来选中的那台；下面三个按钮，未选中已保存项时编辑/删除是灰的，说明行写着原因。
2. 直连分段：下拉里有连过的地址；点「添加」填地址与端口（故意填 70000 应就地报「端口越界（1..65535）：70000」）；
   选中一项后下面地址/端口框被填好；连接成功后这一台出现在下拉开头，「连接历史」多一行；
   断开再连失败一次，历史多一条失败行；点右上「清空」→ 确认后为空态「还没有连接记录…」。
3. 设置页：只有「设备信息」卡 + 「通用」卡（启动/安全与身份/媒体支持/远程解锁服务/外观与操作/诊断/关于）；
   设备 ID 与指纹各点一下应提示已复制；媒体支持两个开关默认关，打开后去被控端页应显示「已允许」且那里没有开关；
   顶栏不再有日志按钮，主控端/被控端页底部日志盒标题行有「查看全部」「清除」。

`DEFERRED: 视觉截图` —— 工程只有 junit，没有 Robolectric/instrumentation，不为截图新增依赖。

## 偏差与决定

1. 被控页媒体授权卡原本不存在 → 新建只读块（见上）。
2. 三个 `settings_*_card` id 原本不存在 → 以「旧 id 不存在 + 源码形状」钉住（见上）。
3. 通用组保留「远程解锁服务」「外观与操作」两个小节（用户给出的清单里没写，但删掉会丢真实设置）。
4. **媒体支持两个开关目前没有消费者**：Android 被控端未实现，没有任何连接路径读它们；
   开关只落盘并在两处显示。这是如实的「配置先行」，不是「已生效」——等被控端落地时在连接建立处读
   `media_allow_camera` / `media_allow_microphone`。
5. 直连下拉是「快速填入」：真正连的仍是下面两个输入框，允许一次性手填不保存（与 ycdesk 的直连页一致）。

## 分支 + head sha + 测试数字

- 分支 `feat/NYCD-186-android-dropdowns`
- 实现提交 `82e6d97b`（本报告随后一个 `docs(report)` 提交补上；分支顶端以 `git rev-parse HEAD` 为准）
- Android 单测 **1128 / 0 / 3**（基线 1082/0/3）；门禁 **10/10**；selftest **44/44**；
  APK sha256 前 16 位 **1f8f71e73df987b6**；dup headroom **749**（digest `314d1f150f11`）。
- 删掉的设置卡：**信令服务器**（整张）、**被控端**（整张）、**主控端**（整张）。
