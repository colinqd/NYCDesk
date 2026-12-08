# NYCD-185 Android 界面改成 ycdesk 的界面与布局

分支 `feat/NYCD-185-android-ycdesk-ui`，从 `main@66dd5b9a` 起，**只动 `apps/android/`**。

## 结论（先看这一段）

- 页面骨架换成 ycdesk 那一套：白底 TopAppBar（品牌 + 页标题 + 状态徽标 + 日志入口）、
  底部四项导航（角色选择 / 被控端 / 主控端 / 设置）、页面内卡片流、底部状态条（连接 · 被控 · 版本）。
- 新增**角色选择页**（hero + 主控端/被控端两张卡片）；主控端页、被控端页、设置页按 ycdesk 的组件重排；
  日志从"只有 logcat"变成页内可看（顶栏「日志」整页 + 各页可收起日志盒）。
- 设计令牌落进 `res/values/{colors,dimens,styles}.xml`，页面代码里不再有十六进制（会话内浮层仍走
  `UiPalette` 的深色半透明——它压在远端画面上，不是页面）。
- 设置页按**角色 × 模式**重排并去重（后到的 `nycd-settings-ia-spec.md` 要求一并做了）：
  被控端 / 主控端 / 信令服务器 / 通用四张卡，**每个设置只有一个可编辑处**；连接页详情里的
  配对码、会话 pin、服务器管理动作全部撤走，只留状态与「在设置里改」。
- 被控端在本端仍不支持，这一点**没有**被"做得像"：被控端页的分段只用来解释两种方式为什么也不行，
  主操作永远禁用；设置里的被控端组只有配对码与只读说明。

## 做了什么（文件:行号）

### 1. 设计令牌

- `apps/android/app/src/main/res/values/colors.xml`：规格 §1 的全部颜色（主色 #4A6CF7 / 深 #3B5DE7 /
  浅 #EEF1FE、页面底 #F0F2F5、卡片白、描边 #E2E8F0、输入底 #F7F8FA、正文/次要/弱三档），
  另加日志盒的两色（深底 + 浅字）。
- `app/src/main/res/values/dimens.xml`：间距 16/12/8、圆角 6/10/14、顶栏 48、状态条 32、导航 60、
  触摸下限 44、输入框 38、字号 12/13/14/18/24。
- `app/src/main/res/values/styles.xml`：`Theme.NYCDesk`（浅色、白状态栏 + 深色图标、深色系统导航栏），
  清单里 `android:theme` 指向它（`AndroidManifest.xml:36`）。
- 形状资源：`bg_card` / `bg_field` / `bg_segment` / `bg_notice` / `bg_badge`。
- 组件实现集中在 `app/src/main/java/com/nycdesk/app/view/UiWidgets.kt`（`Ui` 类）：card / page-top /
  segmented / field / 三种按钮 / notice / 可折叠区 / 日志盒 / 列表行 / 徽标。页面只描述结构。

### 2. 骨架

- `MainActivity.kt:1164 buildRoot`：顶栏 → `pageHost`（五个页面只建一次）→ 底部导航 → 状态条。
- `:1212 buildTopBar`（NY 方块 + NYCDesk + 当前页标题 + 日志 + 状态徽标）、
  `:1258 buildBottomNav`（角色选择/被控端/主控端/设置，选中主色 + 图标着色）、
  `:1309 buildStatusBar`（连接状态 · 被控端未实现 · 版本）。
- 进会话时三件固定件一起隐藏，退出恢复（`enterSessionUi`/`exitSessionUi`），与改前隐藏页签同一条理由。
- 纯 Kotlin 的页面/状态口径在 `view/AppShell.kt`（导航顺序、状态条拼法、徽标语气），有断言。

### 3. 角色选择页（新首页）

`:1341 buildRolePage`：hero（图标 + NYCDesk + 一句副标题）＋两张 role-card（主控端 / 被控端，
图标 + 标题 + 一句说明 + 箭头），点击切页；被控端卡片写明「本端暂不支持」。

### 4. 主控端页

`:1423 buildControllerPage`：page-top（标题 + 状态徽标）→ 本机设备 ID 卡（点击复制，指纹在下面）→
连接方式卡（分段：直连 / 信令服务器）→
- 直连：地址/端口/配对码（端口预填设置里的默认端口）；
- 信令：**服务器选择器**（折叠，行内只「选择」，末尾「管理服务器…（设置）」）+ 配对码 + 输入提示；
- 状态行 / 错误 / 连接进度 / 每屏唯一主操作 / 备用方式；
- 详情（折叠：连接方式与对端、端点配置来源、会话 pin 状态 + 「在设置里改」、直连身份状态、
  界面预览、TLS 说明）；
- 连接日志（可收起）。

`renderServerRow`(`:5090`) 同时喂两处：主控页的选择器（`serverSelectorRow:5129`）与设置里的
**唯一管理面板**（`serverListRow:5235`，含选择/编辑/删除/添加）。

### 5. 被控端页

`:1615 buildControlledPage`：page-top（徽标「未实现」）→ 设备信息卡（设备 ID / 指纹，点击复制）→
连接方式卡（分段可切，两段都只解释；直连是只读监听端口，信令是同一份服务器结论 + 未注册）→
主操作永远禁用 + 桌面端指引 → 本机网络地址（折叠，枚举 IPv4 非回环网卡）→ 连接日志。
没有造媒体授权卡：那是**桌面端被控端**的开关（NYCD-174），Android 没有对应权限可授，
"本端暂不支持"这条事实没有被假装。

### 6. 设置页（按后到的 IA 规格重排）

`:1705 buildSettingsPage`，四张卡顺序固定：**被控端 / 主控端 / 信令服务器 / 通用**。

| 组 | 内容 | 可编辑 |
|---|---|---|
| 被控端 | 配对码（本端不生成）、直连（本端未实现）、信令（未注册）、打开被控端页 | 无（只读说明） |
| 主控端 | 直连：**默认端口**（新增，落盘 `default_port`）、历史连接（填入/清空）；信令：**选择…** | 默认端口 |
| 信令服务器 | **全 App 唯一的列表管理**：添加 / 编辑 / 删除 / 设为当前 / 缺 pin 不能选 | 是 |
| 通用 | 启动（只读）、安全与身份（设备 ID+指纹、**会话 pin**、清除会话 pin / 直连身份 / 服务器身份）、远程解锁（只读，由被控端提供）、外观与操作（方向、滚轮灵敏度）、诊断（诊断读数）、关于（版本/构建/许可） | 会话 pin、灵敏度 |

去重（规格 §2）：连接页详情里的配对码、会话 pin 两个**可编辑框**已删；服务器管理动作从连接页
移到设置；设置里的监听端口/媒体授权/端点配置三项在 Android 上本来就不存在，没有反向补造。
`SettingsCatalog.REMOVED_DUPLICATES` 记录每个被删入口的现位置，测试断言"旧 id 不在清单里、新位置在"。

### 7. 日志

`view/ConnectLog.kt`：80 条环形缓冲（带 `HH:mm:ss`），连接阶段 / 失败原文 / 服务器增删改 /
设置动作都记；主控页与被控页的日志盒、顶栏「日志」整页（`:1897 buildLogPage`）共用一份。

## 验证（命令 + 原文数字）

| 项 | 命令 | 结果 |
|---|---|---|
| Android 单测 | `./gradlew --init-script ~/.capy/work/NYCD-185/build-root.gradle :app:testDebugUnitTest --rerun-tasks`（构建输出 `D:/CapyData/build/nycd185`，不在主工作区） | **1082 / 0 / 3**（基线 1060/0/3，净增 22：`AppShellTest` 5、`SettingsCatalogTest` 8、`ConnectLogTest` 6、`LocalAddressesTest` 3，一条没删没改） |
| Debug 包 | 同上再加 `:app:assembleDebug` | **BUILD SUCCESSFUL**；`D:/CapyData/build/nycd185/gradle/_app/outputs/apk/debug/app-debug.apk`，**sha256 前 16 位 `53f0cc907e2775a4`**（没有装到任何手机上） |
| 门禁 | `python tools/ci/runall.py` | **10/10 PASS** |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |
| dup | 门禁 dup 行 | `19537/1412399`（1.3832%），cap `21186`，**headroom 1649**，`input_digest dc2bfd316dcf`，ratchet `stale`（代码变了，与 md 旧基线不可比；按纪律**没有**跑 `--update-baseline`） |

新增用例清单（全部 JVM、零 `android.*`）：
`AppShellTest`：`navIsRoleControlledControllerSettings`、`eachPageHasItsOwnTitleAndDescription`、
`statusLineIsThreePartsInOrder`、`toneMapsPhaseToTheSameFourWords`、`shellStepsAsideForTheSession`；
`SettingsCatalogTest`：`groupsFollowTheSpecOrder`、`generalSectionsKeepTheListedOrder`、
`everyGroupAndItemHasOneOwner`、`controlledGroupIsReadOnlyBecauseAndroidCannotBeControlled`、
`everyEditableSettingHasExactlyOneRow`、`deletedDuplicatesStayDeletedAndHaveANewHome`、
`pairingCodeIsEditableOnTheControllerPageOnly`、`everyRowExplainsItself`；
`ConnectLogTest`：`keepsInsertionOrderAndTimestamps`、`dropsTheOldestLineBeyondTheLimit`、
`trimsAndIgnoresAnEmptyBufferInTheText`、`clearEmptiesEveryLine`、`clockIsTwoDigitHoursMinutesSeconds`、
`rejectsANonPositiveLimit`；
`LocalAddressesTest`：`loopbackDownInterfacesAndIpv6AreNotShown`、`formatUsesOneLinePerInterface`、
`emptyListSaysWhatToDo`。

### 「我怎么让它红过」

把实现**故意改坏**五处，跑这四个测试类：`22 tests completed, 7 failed`（原文）：

| 改坏 | 变红 |
|---|---|
| 底部导航把 CONTROLLER/CONTROLLED 换位 | `navIsRoleControlledControllerSettings` |
| 被控端组的配对码行改成 `editable = true` | `controlledGroupIsReadOnlyBecauseAndroidCannotBeControlled`、`pairingCodeIsEditableOnTheControllerPageOnly`、`everyEditableSettingHasExactlyOneRow` |
| 往清单里塞回 `settings_listen_port` | `deletedDuplicatesStayDeletedAndHaveANewHome`、`everyEditableSettingHasExactlyOneRow` |
| 日志不再按上限淘汰 | `dropsTheOldestLineBeyondTheLimit` |
| `LocalAddresses.usable` 不再排除 IPv6 | `loopbackDownInterfacesAndIpv6AreNotShown` |

改回后同一命令 `BUILD SUCCESSFUL`。

## DEFERRED（真机 / 视觉）

- `DEFERRED: 真机复验` —— 本机没有模拟器/真机，按 CREW 2026-12-04 口径**不碰任何手机**。
  用户自己验的三步：
  1. 装 `app-debug.apk` 打开：首页应是「角色选择」（hero + 两张角色卡），底部四项导航，底部状态条
     显示「未连接 · 被控端未实现 · 0.4.0」；页面底是浅灰、卡片是白色圆角。
  2. 点「主控端」：顶栏白底（品牌 + 主控端 + 徽标 + 日志）；第一张卡「本机设备 ID」点一下应提示已复制；
     分段切到「直连」/「信令服务器」下方字段整组更换；信令那一组里折叠列表只有「选择」与
     「管理服务器…（设置）」；「详情」展开后没有可编辑的配对码/pin，只有状态与「在设置里改」。
  3. 点「设置」：四张卡顺序 被控端/主控端/信令服务器/通用；被控端组没有任何输入框；主控端组有默认端口、
     历史连接、选择…；信令服务器卡能添加/编辑/删除；通用里有方向、灵敏度、诊断读数、版本。
     再点顶栏「日志」应看到本次操作的记录。
- `DEFERRED: 视觉截图` —— 没有 Robolectric（工程里只有 junit，不为截图新增依赖），
  没有模拟器可用，所以没有自动化截图；上面三步就是视觉验法。

## 与规格/任务书的偏差（如实写）

1. 任务书说"底部导航四项 + 状态条"，设置 IA 规格说"五组"但正文树只有四张卡
   （被控端/主控端/信令服务器/通用，其中通用含 5 个小节）。按正文树实现四张卡、通用 5 小节；
   顺序与标题有断言。
2. 被控端组的"配对码"在 Android 上没有可编辑的对应物（本端不生成码），所以是**只读**说明；
   主控端连接时用的配对码仍在主控页输入（那是连接参数，不是配置项）。
3. "通用 → 外观与操作"是 Android 特有的补充小节（方向 / 滚轮灵敏度），用来承接改前会话抽屉里的
   两个持久化偏好，避免"精简"变成"丢开关"。
4. 连接页的服务器**选择器**仍是一列可点的行（只有「选择」），不是下拉框：平台 View 没有下拉组件，
   自绘一个下拉只是为了长得像，会多一份可失效的交互。
5. `默认端口` 是这一批新增的设置（原来端口框留空、由用户手填）：落盘键 `default_port`，默认 7812。

## 分支 + head sha + 测试数字

- 分支 `feat/NYCD-185-android-ycdesk-ui`
- 实现提交 `2ef3b263`（本报告随后一个 `docs(report)` 提交补上这一行；分支顶端以 `git rev-parse HEAD` 为准）；**Android 单测 1082 / 0 / 3**（基线 1060/0/3）、**门禁 10/10**、**selftest 44/44**、
  **APK sha256 前 16 位 53f0cc907e2775a4**、**dup headroom 1649**（digest `dc2bfd316dcf`）。
