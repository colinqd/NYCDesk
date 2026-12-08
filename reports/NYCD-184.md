# NYCD-184 桌面端换成 ycdesk 界面与布局（Windows + Linux，同一份 Dart）

- 分支：`feat/NYCD-184-ycdesk-ui`（本地，**未 push、未开 PR**）
- 实现提交：`be4b0d6b`（第一版）+ `29dc4dc6`（验收追加的一批）；基线 main `bd53b7fe`。
  本报告在其后提交，分支 head 以 `git log -1` 为准。
- 只改 `apps/desktop_ui/`，加两份产物：`reports/NYCD-184.md`、`reports/assets/NYCD-184-*.png`
- 规格：`D:/CapyData/work/briefs/nycd-ui-ycdesk-spec.md`、`D:/CapyData/work/briefs/nycd-settings-ia-spec.md`
- 参考实现：`D:/CapyData/work/ycdesk-ref`（`windows/src/renderer/css/styles.css` 的 `:root`）

---

## Outcome

桌面端的外观、导航骨架、四页的信息结构全部按 ycdesk 与第二批 IA 规格重做，并用真实窗口截图
（隔离 APPDATA/LOCALAPPDATA、不注入输入）逐页 OCR 回读确认。

**验证数字（都是本轮实测）**

| 项 | 结果 |
| --- | --- |
| `flutter analyze` | `No issues found!` |
| `flutter test -j 1`（全量） | **793 通过 / 2 跳过**（并入 main `328c7d2d` 后的最终树） |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| dup | **20691 / 21595**，headroom **904**，`input_digest 53e1b3edb642`，`ratchet=stale` |

dup 口径：`ratio=0.014372`、cap 21595 = 1.50% × 总 token 1439602、window 40 token、1000 files。
**这 484 点里 319 点来自 main 自己**（`328c7d2d` 干净树实测 21890/21571），本批只花了 165
（原本 294，靠改用 `expectNoKey` 夹具收回 129）。按 CREW 的"新代码必须复用夹具"，本批新的测试都走了
`test/support/` 的现成搭台，没有再贴一份。
**没有跑 `--update-baseline`、没有改 cap/阈值/断言**——那属于合并者的动作（main 上是
`chore(ci): 刷新 dup 基线与 rules.lock`），本分支只如实报数；`ratchet=stale` 是工具自己说
"代码变了、对旧基线不报警"，与"绿"是两件事，一并写在这里。

### rebase 到最新 main（2026-12-08）

开工时基线是 `522db426`，做完发现 main 已前进到 `bd53b7fe`（NYCD-183/185 与 NYCD-182 v2 已合入），
已 rebase。冲突**只有一处**：`pairing_page.dart` 的详情卡。

- 卡头用我的结构（`AppCard(title:, titleTip:, trailing:, child:)`），上游那版 `child: Padding(...)` 的
  旧包装被替换；
- 正文保留 **NYCD-182 v2 的身份判据**：服务端 pin 只信任「列表里这台」或「签名 manifest」
  （`_signedServerPins = trusted.trust?.pins`），未签名的 `endpoint.json`/`signaling.json` pins 只作建议值；
  拒绝文案统一用 `kSignalingMissingPinReason`；详情卡「服务端 pin」的 tip 条件也换成 v2 的写法。
- 冲突块里我这一侧还残留旧的 `_serverPins.isEmpty` 判据（那是 v1 语义），已按 v2 改掉；
  全文件 `_serverPins` 残留引用 **0**（`grep -c` 实测）。
- rebase 后：`flutter analyze` 干净、全量 **774/2**、`pairing_page_test`+`signaling_servers_test` 65/65、
  门禁 10/10、selftest 44/44、主控端截图按合并后的代码**重截**（`NYCD-184-control-signaling.png`）。

---

## 根因：这三件事为什么会发生

1. **同一个设置存在两处可编辑**，界面会替用户选一份赢。第二批要求的"每项只有一个可编辑处"
   不是排版偏好：设置页曾经同时提供监听端口、允许远程输入/摄像头/麦克风、端点 host/port 手填，
   而这些在被控端页与主控端页各有一份。两份"看起来一样"的输入框，用户改哪一份都可能被另一份
   覆盖，出错时没有任何界面痕迹。（NYCD-182 已把设置页里的信令设置删掉，本批把剩下四项也归位。）
2. **被控端的信息结构与安全后果错位**。"允许被控"与"允许远程输入/摄像头/麦克风"是两层同意
   （前者是会话，后者是会话级授权），但旧页把它们摊在同一列里，用户读不出先后；同时 TLS 明文
   后果写在问号提示里，而真正会改变下一步动作的信息（"端口改完要重启被控才生效"）藏在中间。
   本批按"改变下一步动作的留界面、解释进问号、安全后果不进问号"重排。
3. **没有壳**。旧 NavigationRail 只有四项、没有"角色选择"这一页，用户第一次启动是直接落在
   被控端/主控端之一，靠 push 新页在角色间跳。ycdesk 的形态是"品牌顶栏 + 侧栏五项 + 底部状态栏"，
   失败被控时的配对码、连接状态都必须**一直在**，不能依赖当前页自己画。

---

## 改了什么（按层）

### 视觉层（新增）

- `lib/src/theme/desktop_theme.dart`（362 行）：ycdesk `:root` 令牌（`kPrimary`/`kPrimaryDeep`/
  `kPageBg`/`kSidebar*`/`kRadius`/间距）+ 光/暗两套 `ThemeData` + `uiText/uiMono` 两族字体。
  两处**故意偏离原值**并各自有测试记录：
  - 填充面（主按钮、选中段、侧栏选中）用 `kPrimaryDeep #3B5DE7`：`#4A6CF7` 白字只有 4.39:1，
    过不了 AA（`desktop_theme.dart:18`）；
  - 次要文字用 `kTextSecondaryAa #5C6773`：ycdesk 的 `#718096` 在白底上只有 4.01:1（`desktop_theme.dart:47`）。
    令牌原值一并保留，测试里同时钉住"原值是什么"和"用哪个"。
- `lib/src/theme/components.dart`（820 行）：`PageHeader`(60) / `AppCard`(87) / `StatusBadge`(216) /
  `AppTappable`(278) / `AppSegmentedControl`(388) / `CollapsibleSection`(542) / `LogBox`(623) /
  `AppNotice`(735) / `ValueRow`(762)。分段控件与折叠头都是键盘可达的（方向键、Enter/Space、焦点环）。
- `lib/src/shell/role_page.dart`（136 行）：hero + 两张 role-card（`IntrinsicHeight` 包 Row，两卡等高）。
- `lib/src/shell/app_info.dart`：`kAppName='NYCDesk'`、`kAppMark='NY'`、`kAppVersion='1.0.0'`、`kAppTagline`。
- `lib/src/shell/theme.dart` 变成 `export '../theme/desktop_theme.dart';`（旧 import 路径不动）。

### 壳

`lib/src/shell/app_shell.dart`：

- `ShellTab { role, controlled, control, settings, logs }`(46) + `shellTabFromName`(49)；
- `_TopBar`(422)：品牌条（保留系统标题栏，理由写在 build 注释里：双击最大化/贴边吸附/Alt+Space
  属非客户区，`window_manager 0.5.2` 没有系统菜单入口，自己画一条假顶栏会把这些能力一起弄丢）；
- `_Sidebar`(466)：200px 深色，五项带 `nav-<tab>` FocusNode，设置与日志钉在底部；
- 主区 `IndexedStack`(410)：切页保状态（配对表单不清空），每个 child 包一层
  `ExcludeFocus(excluding: i != _tab.index)`——否则 Tab 会先进不可见页的控件（注释在 398-409）；
- `lastTab` 写回设置（`_setTab`），`StatusBar` 放底部。

`lib/src/shell/status_bar.dart`(225)：底部三段 `statusLinkChip` / `statusControlledChip` / `statusVersion`
（+ 被控等待时的 `statusPairCode`），`StatusTone` 挪到 components。

`lib/src/settings/desktop_settings.dart`：新增 `lastTab`（JSON `last_tab`，`copyWith` 透传，
认不出的页名按"没有记录"回落角色页，不写警告）。

### 四页

- **被控端 `controlled_page.dart`**：`PageHeader`+`StatusBadge` 承载阶段；状态卡只留原因与动作；
  设备信息卡；连接方式卡（`controlledRoleCard` 摘要 + `controlledModeSelector` + 直连/信令两组）；
  **媒体授权卡在分段之外**（`controlledAllowInputSwitch`/`Camera`/`Audio`，`_applyMediaPermission`）；
  **信令服务器列表也在分段之外**（折叠）；本机网络地址折叠（默认展开）；本次会话；`LogBox` 默认收起；关于被控。
  硬编码的告警色改 `kDangerText`/`kWarningText`。
- **主控端 `pairing_page.dart`**：`PageHeader('主控端')`；本机设备卡；连接方式卡
  （`pairingModeSelector`，段键 `pairingModeDirect`/`pairingModeSignaling`）；历史连接列表
  （`pairingServerSelect`、行 `pairingServerRow-<addr>`、`pairingAddServerButton`/`pairingRemoveServerButton`）；
  配对码字段；信令组（折叠列表 + 手填两格 + `pairingSignalingStatus`）；详情卡；`LogBox`；`pairingOpenSettings`。
- **设置页 `settings_page.dart`**：整篇重写为四张大卡 `settingsControlledGroup` / `settingsControllerGroup` /
  `settingsServersGroup` / `settingsGeneralGroup`。被控端组 = 配对码 + **只读** `settingsListenPortFact`/
  `settingsListenPortHint` + TLS + 明文后果 + `settingsMediaMovedNote` + 画面质量（预设 `settingsQualityGroup`，
  高级折叠 `settingsQualityAdvanced` 含帧率/码率/最大宽度/捕获源）+ 保存 + 选择器 + 注册状态；
  主控端组 = 默认端口说明 + 历史连接（`settingsHistoryRow-<addr>`/`settingsClearHistoryButton`/
  `settingsHistoryEmpty`）+ 同一个选择器；信令服务器组 = `SignalingServerListCard(keyPrefix: settings)`（唯一管理面板）；
  通用组 = 启动/安全与身份/远程解锁/诊断/关于。**已删除** `settingsEndpointSection` 整段与 `endpointStore` 参数。
- **日志页 `logs_page.dart`**：整页化——`logsCount`（"最近 N 行 · 显示 M 行"）、级别过滤
  （`logsFilterAll/Info/Warning/Error`）、`logsCopyButton`/`logsExportButton`/`logsOpenDirButton`、
  `logsList`/`logsEmpty`/`logsOpenError`/`logsExportMessage`。`log_buffer.dart` 新增 `enum LogLevel` 与
  `logLevelOf`（宽进错误：error/exception/失败/错误/拒绝/无法；warn/警告/重试/降级/不可用）。

### 去重（本批自查加的一条）

第一版 dup headroom 只剩 **368**（合并前的总量口径）。按"新代码复用、不复制粘贴"把两处同构代码
抽成一份，余量回到 **603**（合并前口径）/ **764**（rebase 到 `bd53b7fe` 之后的口径）：

- `lib/src/connect/link_mode_selector.dart`（44 行）：两页的 `AppSegmentedControl<LinkMode>` 构造完全同形
  （只有 key 前缀不同），抽成一个组件，`keyPrefix` 决定 `pairingModeSelector`/`controlledModeSelector`；
- `IdentityProbe.readOrError()`：两页的 `_loadIdentity` 里"读到 / 不可用 / 读取失败都收敛成一张能显示的卡"
  这段逐字相同，收进 `identity_probe.dart`。

---

## 断言的删改，逐条说明

改测试的原则：**旧断言被删，必须点名现在由哪条新断言覆盖**，否则等于用"删掉它"换绿。

| 删掉 / 改掉的旧断言 | 为什么 | 现在谁覆盖 |
| --- | --- | --- |
| `app_shell_test`: `expectKey('navControlIcon')`、`pairingConnectField`、`pairingServerSelect`、`settingsCommonSection` 等旧布局 key | 布局整页重写，key 变了 | `app_shell_test` 新的五项顺序 + `nav-*` 焦点顺序；`pairing_page_test`/`settings_layout_test` 里各自的 `find.byKey` |
| `app_shell_test`: 三处 `y` 坐标比较（角色卡在 selector 之上等） | 版面换了两栏/三段，`y` 序不再表达意图 | `app_shell_test`「侧栏五项：顺序 = 视觉顺序」+「状态栏三段」+ 窄窗 900 宽不溢出 |
| `settings_page_test`: 监听端口可编辑 2 条（`savedSettings.controlled.listenPort`、`pushed?.listenPort`、留空提示文案） | 端口按第二批要求改**只读**，唯一可编辑处回到被控端页 | `settings_page_test`「监听端口只读（`settingsListenPortFact` 显示事实 + `settingsListenPortHint` 指向被控端页）」；被控端页那条 `controlledDirectPortField` 用例仍在 |
| `settings_page_test`: 媒体三开关 2 条（`savedSettings.controlled.allowRemoteCamera/allowRemoteAudio` 等） | 三个开关搬回被控端页媒体授权卡 | `controlled_page_test` 的 `controlledAllowInputSwitch/Camera/Audio` + `_applyMediaPermission` 用例；设置页侧由 `settings_layout_test` 的 `expectNoKey('settingsAllowInputSwitch'…)` 与 `settingsMediaMovedNote` 覆盖 |
| `settings_page_test`: 端点 UI 4 条（`endpointStore.saved`、`settingsEndpointSource`、scheme/越界提示、恢复默认、`endpointChanges`） | 端点配置整段删除（信令服务器管理面板取代），设置页不再吃 `endpointStore` | 底层行为仍由 `pairing_page_test`（端点持久化与页面来源展示）与 `desktop_settings_test` 覆盖；设置页侧新增「端点整段删除」（`settingsEndpointSection`/`settingsHostField`/`settingsPortField`/`settingsSaveEndpointButton` findsNothing） |
| `settings_page_test`: 首屏 ≤ 4 项、高级区默认收起 | 四组大卡替代了"首屏 4 项"的旧口径 | `settings_layout_test`「四组顺序固定」+「质量高级折叠默认收起（`settingsQualityAdvanced`）」+ 1200×800 不溢出 |
| `pairing_page_test`: 详情卡按文本"连接方式"断言收起 | 文案改了（"直连 · 对端"），按标题断言会误判 | 改成看**值**：收起时 `find.text('直连 · 对端')` 消失 |
| `controlled_page_test`: 媒体卡"在分段控件之上/按 y 序"断言 | 媒体卡现在排在「连接方式」卡**之后**，y 序不再表达"在分段之外"（换分段时上面的卡高度变，卡会位移 102px——我第一次就是在这里红的） | 改成**结构性**断言：`controlledMediaCard` 不是 `controlledDirectCard` 的子孙、也不是 `controlledSignalingCard` 的子孙，且两种分段下各只有一份（见下"红过记录" D） |
| `info_tips_test`: 设置页问号表 7 条 + `_kSettingsMediaTips` | 三个媒体开关搬走后它们的问号也跟着走 | 设置页问号表改为 5 条；媒体三条问号由 `controlled_page_test` 的 InfoTip 用例覆盖 |
| （第三批反转）`settings_layout_test` 的 `expectNoKey('settingsAllowInputSwitch'…)` 与 `settingsMediaMovedNote` | 追加要求：摄像头/麦克风开关**搬回设置页**通用组 | 改成断言 `settingsMediaSupportCard` 在、三个开关各 `findsOneWidget`；`settingsMediaMovedNote` 整段删除（同一页就能改到，不需要"去哪改"的提示） |
| （第三批反转）`settings_layout_test` 的 `find.text('设备 ID') findsNothing` / `settingsContainerName` findsNothing | 追加要求：设备 ID / 指纹 / 容器名要在设置页设备信息卡里显示 | 改成 `expectKey('settingsDeviceInfoCard')` + 有探针时 `settingsDeviceId` 有值（`settings_page_test` 的新用例）；旧的"可编辑 pin/端口" key 仍然 findsNothing |
| （第三批）`controlled_page_test` 的媒体开关 3 条（`.value`、点击写盘、重启提示） | 被控端页那张卡改成只读 | 换成「卡内没有 `Switch`/`SwitchListTile`」「三行状态词」「在设置里改真的跳设置页」「设置值 → 状态词 + 宿主 `--allow-camera` 参数」四条新断言 |
| （第三批）`info_tips_test` 被控页媒体两条 tip（`controlledAllowCameraTip`/`AudioTip`） | 开关搬走后那两个问号不存在了 | 改成 `controlledMediaScopeTip` 一条（"为什么这里只读"）+ 设置页 `settingsMediaSupportTip`（安全后果 + 重启才生效） |

**没有放松任何一条安全口径**：TLS/明文后果仍在设置页；"允许远程输入"现在**唯一**入口是
设置页的 `settingsAllowInputSwitch`（第三批从被控端页搬走，被控端页那份变成只读状态词）；
配对码仍是唯一凭证；缺 pin 的信令服务器仍不可选；文件传输/摄像头/
远程解锁入口都在；媒体授权卡仍在分段之外。

---

## 「我怎么让它红过」记录

十五条新断言各做了一次**故意改坏 → 跑那条用例必须红 → 还原 → 必须绿**的实验（脚本跑完即删，
只碰 `lib/`，不留在仓库）。实测输出（`rc` 是 `flutter test` 退出码）：

| 断言 | 我改坏了什么 | 结果 |
| --- | --- | --- |
| A `theme_tokens_test`: 页面层不许有 `Color(0x…)` | 在 `logs_page.dart` 插入 `const Color leak = Color(0xFF123456)` | 改坏后 rc=1（红，期望）；还原后 rc=0 |
| B `settings_layout_test`「去重」 | 把已搬走的 `Switch(key: settingsAllowInputSwitch)` 塞回设置页主控端组 | 改坏后 rc=1；还原后 rc=0 |
| C `app_shell_test`「侧栏五项」 | 交换侧栏"角色选择"与"被控端"两项 | 改坏后 rc=1；还原后 rc=0 |
| D `controlled_page_test`「媒体授权卡在分段之外」 | 把 `_buildMediaCard(context)` 塞进 `controlledDirectCard` 的 children | 改坏后 rc=1；还原后 rc=0 |
| E 配对码「空着不报错」 | 把 `errorText` 换回旧的"不是 6 位就红" | 改坏后 rc=1；还原后 rc=0 |
| F 状态栏版本 = `v0.4.1` | 把 `kAppVersion` 改回 `'1.0.0'` | 改坏后 rc=1；还原后 rc=0 |
| G 顶栏不许有按钮 | 在顶栏插一个 `IconButton(key: topBarLogsButton)` | 改坏后 rc=1；还原后 rc=0 |
| H 清除按钮真的清缓冲 | 把 `onClear: controller.clearHostLog` 改成空函数 | 改坏后 rc=1；还原后 rc=0 |
| I 「查看全部」真的跳整页日志 | 壳里 `onOpenLogs: () {}` | 改坏后 rc=1；还原后 rc=0 |
| J 设备信息卡真的画设备 ID / 指纹 | 把设备 ID 那行换成空值 + 换 key | 改坏后 rc=1；还原后 rc=0 |
| K 设备信息不再出现在被控端页 | 往被控端页塞一个 `SizedBox(key: controlledIdentityCard)` | 改坏后 rc=1；还原后 rc=0 |
| L 设置里的媒体开关真的写盘 | 在 `_applyMediaSupport` 里提前 return（不落盘） | 改坏后 rc=1；还原后 rc=0 |
| M 被控端那张卡没有可编辑开关 | 往媒体卡里塞一个 `Switch` | 改坏后 rc=1；还原后 rc=0 |
| N 「在设置里改」真的去设置页 | 把 `onPressed` 改成 `null` | 改坏后 rc=1；还原后 rc=0 |
| O 两处读同一个设置值 | 让媒体卡忽略 store、直接读 `const ControlledSettings()` | 改坏后 rc=1；还原后 rc=0 |

另外，D 的第一版断言（换分段后这张卡的屏幕矩形必须一模一样）**是我自己写红过的**：实测
`Rect.fromLTRB(110,768,1090,1082)` → `(110,666,1090,980)`，位移 102px，因为上面的「连接方式」卡
换分段后高度变了。那次红证明了"y 序"这条判据从一开始就在检查错的东西，才改成结构断言。

---

## 验收追加：2026-12-08 的五条（第二批 / 第三批）

做完第一版后 Captain 追加了五条，都已在 `29dc4dc6` 里：

### 1. 状态栏版本号 0.4.1（选了"首选"方案）

旧版显示 `v1.0.0`——那是 `pubspec.yaml` 的 Flutter 版本，不是产品版本。产品版本是仓库根的 `VERSION` 文件 = `0.4.1`（升级清单与安装包都读它）。

- `apps/desktop_ui/pubspec.yaml`：`version: 0.4.1+401`（`+401` 是 4.0.1 的构建号，Windows 的
  exe VERSIONINFO 会跟着变；`flutter build windows` 仍成功，实测见下）。
- `lib/src/shell/app_info.dart`：`kAppVersion = '0.4.1'`，状态栏/关于卡都读它。
- 断言（两处，互相咬合）：`theme_tokens_test` 钉「pubspec 版本 == 仓库根 VERSION == kAppVersion」；
  `app_shell_test` 按**字面量**断言状态栏是 `v0.4.1`（钉常量就成了自证）。
- 红证：把 `kAppVersion` 改回 `1.0.0` → 状态栏用例红（rc=1），还原后绿。

### 2. 配对码不再一进设置页就红

旧：`errorText: … length == 6 ? null : '需要 6 位数字'`，于是**用户还没输入**就显示红字（截图里看得见）。
现在：空 → 不报错（只留 helper「填满 6 位即保存」）；非空且不足 6 位 → 报；填满 → 红字消失。
新用例覆盖三段（初始 `findsNothing` / 输入 3 位出现 / 填满后消失），红证：换回旧逻辑即红。

### 3. 设备信息卡搬到设置页「通用」组

- 删：被控端页 `controlledIdentityCard`（含设备 ID、指纹、密钥容器）、主控端页 `pairingDeviceCard`；
  两页的 `identityProbe` 参数、`_loadIdentity`、`_identity` 状态一并删掉（不是隐藏，是不再存在）。
- 加：设置页通用组**第一张**卡 `settingsDeviceInfoCard`——设备 ID、指纹（各有复制按钮
  `settingsDeviceIdCopy` / `settingsDeviceFingerprintCopy`）、密钥容器，全部只读；
  「重新生成身份」「导入 manifest」「信任来源」仍在「安全与身份」小节，没搬进这张卡。
- 断言：两页两张卡 `findsNothing`；设置页卡有值、可复制、卡内 `TextField` `findsNothing`（只读）。
- 副作用要说清：第二批时"设备 ID / 容器名不出现在设置页"是**去重**要求，这条追加把它反过来了——
  现在「设置页设备信息卡」是唯一显示处，`settings_layout_test` 的旧 `findsNothing` 已按新口径改成
  "卡在、且只有这一处"。

### 4. 日志入口：顶栏没有，页底有「清除 / 查看全部」

- **顶栏本来就没有日志按钮**（第一版就把顶栏做成"品牌条"，只有 logo + 名字），所以这一条没有可删的按钮。
  为防以后被加回来，加了一条**守卫断言**：`appTopBar` 内不许出现任何 `IconButton` / `TextButton`；
  故意插一个按钮验证过会红。
- `LogBox` 新增 `onClear` / `onOpenAll` 两个能力（`lib/src/theme/components.dart`）：
  - 被控端 `controlledLogClear` / `controlledLogOpenAll`（清 `controller.clearHostLog()`）；
  - 主控端 `pairingLogClear` / `pairingLogOpenAll`（清 `LogBuffer.clear()`）；
  - 清除只清**内存里的这一份**：`LogBuffer.clear()` 不碰磁盘文件（`log_buffer.dart` 的注释与按钮 tooltip
    都写明"只清界面上的这份缓冲，不删磁盘上的日志文件"）。
  - 顺手修了一个真 bug：空态文案原来被 `_expanded` 挡着，清完日志后**屏幕上什么也没有**；
    现在空态不受折叠影响，清完立刻看到「暂无日志」。
- 「查看全部」走壳的 `_setTab(ShellTab.logs)`（`onOpenLogs` 回调），整页日志自己的复制/导出/打开目录不动。

### 5. 摄像头 / 麦克风开关搬到设置页（以及一个我做的推断）

- 设置页通用组新增 `settingsMediaSupportCard`（「媒体支持」）：远程输入、摄像头、麦克风三个
  `SwitchListTile`（`settingsAllowInputSwitch` / `settingsAllowCameraSwitch` / `settingsAllowAudioSwitch`），
  改完立刻写盘；作用域、安全后果与"重启才生效"收进这张卡的问号。
- 被控端页的媒体授权卡改成**只读**：三行「已允许 / 未允许」（`controlledMediaStateInputLabel` 等）
  + 「在设置里改」（`controlledMediaOpenSettings`，走壳跳设置页）+ 宿主在跑时的重启按钮。
  卡内 `Switch` / `SwitchListTile` `findsNothing`——这条有专门断言，红证见表 M。
- ⚠️ **推断（请 Captain 确认）**：要求只说"摄像头和声音"，但同时要求被控端那张卡"不再放可编辑开关"。
  两条同时成立时，「允许远程输入」会变成**一个可编辑处都没有**。所以我把它一起搬进同一张
  「媒体支持」卡（默认仍是开）。如果希望它留在被控端页当唯一例外，改回来只需恢复一个开关。

---

## 验收追加：2026-12-08 的第六批（服务端身份不用手填）

**问题**：信令服务器要校验服务端身份，靠一条 64 位十六进制的 pin。旧流程是**每个用户都得手打这一串**，
或者留空——留空那台就用不了。可官方服务器的 pin 是发布包里的 `signaling.json` 签发的，用户手里没有这条串、
也不该有：他要做的是"连上我买的那台"，不是背一个哈希。

**改法：pin 由程序决定，用户只填地址。**

| 优先级 | 来源 | 何时命中 | 用户在对话框里看到 |
| --- | --- | --- | --- |
| 1 | 内置配置 `signaling.json` 的 `ca_pin` | 地址与发布包的 `addr` 一致（官方服务器） | 服务端身份：内置配置（无需手填） |
| 2 | 这条记录已保存的 pin | 编辑时地址没变 | 服务端身份：沿用这条已保存的指纹 |
| 3 | 「高级」里手填 | 自建服务器，用户确实有指纹 | 服务端身份：按「高级」里手填的指纹 |
| 4 | 都没有 | 以上都不成立 | 还没确认这台服务器的身份：保存后这台不能使用 |

- 解析**只有一处**：`resolveSignalingPin()`（`lib/src/connect/signaling_servers.dart:160`，返回
  `(SignalingPinSource, String)`）。对话框保存与那行预览都调它——所以"看到的那句话"和"存下去的值"
  不可能不一致（两处各写一套是这类界面的经典 bug：说内置、存手填）。
- 数据来源**只有一处**：控制器上的 `suggestion`（`main()` 把 `signaling.json` 读成它，
  `lib/main.dart:169-183`）。卡片直接读 `controller.suggestion`，不再自己读盘。
- 对话框：常显的 pin 输入框删掉，换成一行结论（`signalingServerPinSource`）；手填框收进折叠
  `signalingServerAdvancedPin`（默认收起，里面的 `signalingServerPinField` 没变）。
- 换地址：那一格里如果只是**原来那条的 pin**（用户没手改过）就清空（`signaling_servers_ui.dart`
  地址 `onChanged`）。不这么做，旧身份会被当成"手填的指纹"钉到新地址上——这是本批最危险的一个坑。
- 没来源的一台：**能保存**，但 `canSelect()==false`、副标题 `未确认身份，不能使用`、行内同一句。
  "存得下但用不了"比"存不下"好：用户能先记账，回头补身份；而后台永远不会静默信任一台陌生服务器。

**文案三处一起改**（同一件事只许有一种说法）：

- `SignalingServerEntry.pinStatus`：`缺 pin，不能使用` → `未确认身份，不能使用`
- `kSignalingMissingPinReason`：`这台服务器没有 pin，…` → `这台服务器还没确认身份，…`
- `TLS_PIN_MISMATCH` 的用户文案（`lib/src/pairing/pairing_error_text.dart:59`）：先给结论
  **`服务器身份变了：…`**，再说"换过证书就编辑这台、展开「高级」更新指纹；没换过就先停下确认对面是谁"。
  旧文案开头是"服务器证书不匹配"，用户读到的是"网络/证书出问题"，会去查网络——而这件事跟网络无关。

**② 「连上去取服务端 SPKI 再弹确认」（TOFU）没有实现。** 桌面端没有"不带 pin 也能拨通并报出对端 SPKI"
的能力：`nycdesk_client.exe` 的 `--via-signaling` 强制要求 `--tls-pin`（`native/client/main.cpp:1119`），
`probeSignaling()` 也要 caPin；FFI 侧有 `nycdesk_peer_spki_pin`（`native/ffi/nycdesk_ffi.h:391`）但 Dart
绑定没导出。这属于 `native/`，本批禁止改，所以这一条**如实标未做**，不作假验收（见 Needs）。

### 三问（逐条，用户 2026-12-08 的规则）

| 改动 | 三问：必须 / 客户需要 / 缺了达不到要求 |
| --- | --- |
| 内置配置自动填 pin | 必须=是；客户需要=是；缺了达不到要求=是（官方服务器用户不该知道 pin 存在） |
| 已保存的 pin 优先于手填 | 必须=是；客户需要=是；缺了达不到要求=是（改个名字就把身份冲掉是数据损坏） |
| 手填收进「高级」 | 必须=是；客户需要=否（自建服务器用户需要，但默认不该看见）；缺了达不到要求=是（自建服务器没别的路填指纹） |
| 没来源 → 不可选 + 「未确认身份」 | 必须=是；客户需要=是；缺了达不到要求=是（否则静默信任一台陌生服务器） |
| `TLS_PIN_MISMATCH` 文案结论前置 | 必须=是；客户需要=是；缺了达不到要求=否（但旧文案会把人引到网络方向，见 Lesson 8） |
| 删掉 `bundledSignalingConfig()` 助手与三页接线 | 必须=是（同一份配置两个真相）；客户需要=否；缺了达不到要求=否 |

### 删改的旧断言（4 条，各有替代）

| 旧断言 | 为什么改 | 现在谁覆盖 |
| --- | --- | --- |
| `status_bar_test`：`contains('服务器证书不匹配')` | 文案换成结论前置 | 同一处改成 `contains('服务器身份变了')` |
| `ffi_pairing_gateway_test`：`contains('服务器证书不匹配')` + `contains('pin')` | 同上；用户文案里不再出现 pin 这个词 | 改成 `contains('服务器身份变了')` + `contains('证书')` + `contains('高级')` |
| `signaling_servers_test`：`pinStatus == '缺 pin，不能使用'` | 文案换了 | 同一处断言新串 `未确认身份，不能使用` |
| `controlled_page_test`「添加一台：就地校验地址与 pin」里直接 `enterText(signalingServerPinField)` | pin 框现在在「高级」折叠里 | 先断言 `findsNothing`、点开 `signalingServerAdvancedPin` 再填；后面的校验/保存断言一字未改 |

### 红证（P / Q / R / S / T）

| 断言 | 改坏了什么 | 结果 |
| --- | --- | --- |
| P 内置配置自动填 pin（`signaling_dialog_test` ①） | `resolveSignalingPin` 的内置分支 `if (bundledAddr != null &&` → `if (false && …` | rc=1 → 还原 rc=0 |
| Q 未确认的一台选不中（`signaling_dialog_test` ③） | `canSelect(addr) => refusalFor(addr) == null` → `=> true` | rc=1 → 还原 rc=0 |
| R 换地址后旧 pin 不跟过去（`signaling_dialog_test` ④） | 地址 `onChanged` 的清空改成 `if (existing != null && false)` | rc=1 → 还原 rc=0 |
| S `服务器身份变了` 文案（`status_bar_test`） | 文案改回 `服务器证书不匹配` | rc=1 → 还原 rc=0 |
| T 页面→卡片→对话框这条接线（`controlled_page_test`「内置配置：在这页添加官方服务器」） | 卡片把 `bundled: controller.suggestion` 传成 `null` | rc=1 → 还原 rc=0 |

T 是本批特意补的一条：P 只证明"解析函数对"，不证明"配置真的走到了对话框"。这条从被控端页点开对话框、
填官方地址、保存，断言存下来的 `pin` 等于内置值且 `canSelect` 为真——它红了才说明接线是活的。

---

---

## 并入最新 main 之后的实测（2026-12-08 傍晚）——**门禁 9/10，dup 红，红在 main 上**

我做完第六批时 main 已经前进到 `328c7d2d`，而且 **NYCD-184 的前五批早就被 Captain 合进去了**
（`d968744e merge(desktop): NYCD-184 界面改成 ycdesk 布局 + 设置按角色×模式重排`）。
所以本分支在 `41adbfb0` 之后只剩"pin 这一批"，并入 main 之后是 `cad1c17c`（merge）+ `ee6d741b`（复用夹具）。

**唯一冲突是生成物**：`reports/stage-b-metrics.md`（门禁 `metrics.py` 的产物，两边各自刷新过）。
按 CREW 口径取主树版本、再由门禁按合并后的树重新生成，没有手改任何数字。源码零冲突——
NYCD-187 改的是 `executable_paths` / `signaling_probe` / `controlled_host`，与本批的文件不重叠。

### 并入后的实测

| 项 | 结果 |
| --- | --- |
| `flutter analyze` | `No issues found!` |
| `flutter test -j 1` | **793 通过 / 2 跳过** |
| `python tools/ci/runall.py` | **9/10**——`dup` FAIL，其余九道 PASS |
| `python tools/ci/runall.py --selftest` | **43/44**（见下，是 dup 红的连带） |

### dup 这 484 点余量是谁花掉的（证据链）

| 被测的树 | 怎么量的 | dup / cap | headroom |
| --- | --- | --- | --- |
| **纯 main `328c7d2d`** | `git worktree add --detach <tmp> 328c7d2d` 后在那里跑 `dupcheck.py` | **21890 / 21571** | **−319** |
| 本分支并入后 | 本 worktree | **22078 / 21594** | **−484** |

两个数字合起来只说明一件事：**main 自己已经超支 319 点**，本批再花 165 点（−484 − (−319)）。
本批原来的成本是 165 + 129；那 129 靠"改用自己的 `expectNoKey` 夹具"已经收回来了（见 `ee6d741b`）。

- 我没有抬 `ratio_max`、没有改 cap 公式、没有动 `dup_baseline.json`（`ratchet=stale` 如实报：
  基线 `5544123ac92b` 与本次 `044945527efc` 不可比，工具本轮不报警）。
- 十个最大的重复块**全在别人范围**：`native/linux_media/socket_linux.cpp ↔ native/win_media/socket_win.cpp`
  （84 / 81 token，同构的跨平台 socket 封装）、`native/client/main.cpp ↔ session/client_runner.cpp`（70）、
  `tls_openssl.cpp ↔ tls_schannel.cpp`（69 / 64）、`capture_dxgi.cpp ↔ capture_gdi.cpp`（66）、
  `FileSenderTest.kt ↔ FileTransferControllerTest.kt`（91）、`DirectTargetBook.kt ↔ ServerBook.kt`（65）、
  `upgradehttp_internal_test.go ↔ w16_test.go`（70）。按 CREW「合并引发的 dup 红，责任在合并者，
  处理方式只能是抽公共段」，这些要由 NYCD-187 / NYCD-186 的合并者或新开一张去重单来收。
- 本批能做的都做了：新测试先找 `test/support/` 的夹具，不复制粘贴（`signaling_dialog_test` 用
  `loadedSignalingServers(suggestion:)`，接线用例用 `signalingPageHarness(suggestion:)`）。

### 结局：NYCD-188 把 main 的 dup 超支修掉了

写上面那段之后 main 又前进了两步：`7486d3ef` 合入 NYCD-188（把跨平台 socket / TLS / capture 那些
重复段抽成一份，dup 21843 → 20503），`9fbe49eb` 刷新 dup 基线（headroom 1068，digest `6d13b02b`）。
本分支再并一次（`2259b87c`）之后，dup **PASS**：20691/21595，headroom **904**。
也就是说：那 484 点确实是 main 的超支 + 本批 165 点合起来的；main 修好之后，本批花得起。

### selftest 43/44 的唯一 MISS 不是第二个问题

`SELFTEST partial_banner MISS`：这条用例要求 `runall.py --only dup` 在首行打 `PARTIAL:` 横幅。
dup 现在 FAIL，`--only dup` 的首行成了 `FAIL dup …`，横幅没出现，于是用例判 MISS。
其余 43 条仍 DETECTED。**把 dup 修绿，这条会自动回 44/44**——不要为了它去改 selftest。

---

---

## 第七批：被控端信令服务器列表搬进「经服务器注册」卡（用户 2026-12-08 定）

用户的原话是"桌面版被控端的信令服务器列表移到信令服务器模式的卡片中"。我原来把它做成**独立的卡、
放在分段之外**（理由写在代码注释里：注册到哪台服务器是与"这次会话怎么走"无关的持续事实）。
用户改了这个位置，理由也清楚：**列表和"经服务器注册"本来就是同一件事**，分在页面另一段时，
用户要在上半段和下半段之间来回找。

- 删：`_buildSignalingServersCard()`（连同外层 `AppCard(key: controlledSignalingServersCard)`）。
- 加：`_buildSignalingServersSection()` 挂进 `_buildSignalingCard()` 的底部（`controlledSignalingCard`），
  外面一条 `Divider` 隔开。键 `controlledSignalingServersBody` / `Toggle` / `Hint` / `Tip` 全部保留，
  选中、删除、收起、pin 校验的行为一字未改。
- **代价写清楚**：选「直连」分段时列表不画了。落在直连分段时"我这台注册到哪台"仍然读得到——
  「连接方式」卡的两行摘要里有一行 `controlledRoleSignaling`（这是我一直保留那一行的原因）。
- 断言改成结构性的：列表是 `controlledSignalingCard` 的**子孙**（`find.descendant`），
  直连分段下行不可见、信令分段下可见；四组列表用例补"先切到信令分段"。
- 红证 U：把这一段挂回页面 children（卡外）→ 结构断言 rc=1；还原 rc=0。

**三问**：必须=是（用户指定位置）；客户需要=是（少一次上下翻找）；缺了达不到要求=否
（功能仍可用，但用户明确要这个位置，所以做）。

## 真实窗口截图（隔离 APPDATA / LOCALAPPDATA，未注入输入）

产物：`reports/assets/NYCD-184-{role,controlled,control-signaling,settings,logs}.png`
（drive 另存 `renders/NYCD-184/`）。

**怎么截的**（最终版）：`flutter build windows --debug` → `Start-Process` 带隔离的 `APPDATA`/`LOCALAPPDATA`
→ `EnumWindows` 找本进程的 `FLUTTER_RUNNER_WIN32_WINDOW` → **`PrintWindow(hwnd, hdc, PW_RENDERFULLCONTENT)`**
让窗口自己画一遍 → 保存 → `Wait-Process` 确认进程真的退出。

**为什么从 `CopyFromScreen` 换成 `PrintWindow`**：这一轮取证时**用户正在用这台机器**（前台是 SolidWorks），
`SetForegroundWindow` 被 Windows 的前台锁拒绝——第一次截出来的 `settings.png` OCR 出来是 SolidWorks 的界面。
两个修法一起上：
1. 脚本加判据：前台必须是**我们这一个** hwnd（`GetForegroundWindow()` 对比 + 置顶兜底），抢不到就退出并报
   `foreground refused`，绝不截别人的窗口；
2. 改用 `PrintWindow(PW_RENDERFULLCONTENT)`：**不抢前台**，也不会把压在上面的窗口拍进来，
   Flutter 的 D3D 窗口在 Win10/11 上能正确重绘（实测 `printwindow=True`，OCR 读到 `NYCDesk`）。
   于是取证既没有打扰用户，也没有隐私风险。
早期几张（含第一版报告里的）是 `CopyFromScreen` 截的，条件相同（窗口在前台且没被遮）；最终交付的 5 张都是 `PrintWindow`。
**没有** `SendInput`/`keybd_event`/`mouse_event`/`SendKeys`，也没有对任何窗口 `PostMessage` 点击：
页签靠预置 `%APPDATA%\nycdesk\desktop-settings.json` 的 `last_tab`，主控端页的信令分段靠
`--dart-define=NYCDESK_INITIAL_MODE=signaling` 重新构建一次（编译期常量，发布包里没有值）。

**每张都做了 OCR 回读**（Windows OCR，2× 放大后识别，读回文本存 `~/.capy/work/NYCD-184/shot/out/*.txt`）：

- `NYCD-184-role.png`：品牌条 `NYCDesk / NY`；侧栏 `角色选择 / 被控 / 主控 / 日志`；
  状态栏 `本机不监听任何口`、`连接 未连接 · 被控未启动`；hero `NYCDesk` + `安全、高效的远程桌面控制工具`；
  两张角色卡 `主控端 / 被控端` 与各自一句说明；状态栏右端 **`v0.4.1`**。
- `NYCD-184-controlled.png`：`被控端`、`允许被控（开始等待连接）`、`要先在「设置」里设定 6 位配对码——它是唯一的进门凭证`、
  设备信息（设备 ID/指纹/密钥容器）、`连接方式`、`直连/信令服务器`、`两条路同时成立，下面的分段只切换哪一组设置（不是二选一）`、
  `信令服务器`卡。
- `NYCD-184-control-signaling.png`：`主控端`、本机设备、`连接方式`（信令段选中 → `经服务器找到对方`）、
  `信令服务器列表` + `＋添加服务器` + `下面两格可以手填；手填的服务器盖上面的选择`、`服务器/配对码`、`连接`、
  `默认端口与历史连接在设置里改`。
- `NYCD-184-settings.png`：`被控端`组——配对码（**初始只显示 helper「填满 6 位即保存」，没有红字**）、
  `监听口 7812`、`在被控端页改（改完要重启被控）`、`会话通道使用 TLS` + `关闭意味着媒体与输入在网络上明文传输`、
  画面质量（清晰推荐/均衡/自定义高级、`当前生效：不缩放 · 码率不限 · 30 fps`、`高级：帧率/码率/最大宽度/捕获源`）、
  `信令服务器模式`与注册状态、状态栏 `v0.4.1`。**「媒体支持」卡与「设备信息」卡都在通用组，
  在本图的窗口高度之下**（见已知限制）。
- `NYCD-184-logs.png`：`错误 / 复制 / 导出 / 最近 3 行 / 打开日志目录`、日志正文
  （`[nycdesk] 信令：缺少信令（缺 signaling.json）`、`[nycdesk] 托盘可用=true`）。

**已知限制（如实写）**

- 屏幕工作区 1920×1032，而应用把窗口高度夹到 1100（`window_manager` 的 `WM_GETMINMAXINFO` 用
  `setMinimumSize(900,640)` × DPR 算出来的 min track size），一旦 `SetWindowPos` 就会被夹住并裁掉底部状态栏。
  所以五张都按应用自己的初始尺寸 **1280×820** 截，**窗口以下的内容不在图里**：被控端页的媒体授权卡（只读那三行）、
  设置页的主控端/信令服务器/通用三组（**「设备信息」卡与「媒体支持」卡都在这三组里**）。这些都有 widget 测试断言，
  但没有真实窗口截图。要一张能看见它们的图，需要在 1080 以上的屏幕或让应用支持窗口内滚动截图——本批没做，`DEFERRED`。
- 这台机器只能验 Windows；Linux 未实机跑（同一份 Dart，`forCurrentPlatform` 的 POSIX 分支已有用例）。
- 每次隔离启动都会让宿主生成一个新的 `NYCDesk.DeviceIdentity.*` 身份（截图里能看到三个不同的
  `nycdesk-host-…`）。它们是**用户级持久**的 CNG 容器；我没有删（删除类的后果不可逆，且归属只能靠
  截图里的乱码数字判断，删错就会让用户被迫重新配对）。用户真实安装包的容器没有被碰。
- 截图用的 `nycdesk_host.exe`/`nycdesk_ffi.dll`/`nycdesk_client.exe` 来自本机已安装包（main 的产物）：
  本批没有改 `native/`，worktree 里也没有 `build/win_media`（构建脚本在缺宿主时会 `FATAL_ERROR`，
  这是设计如此），用 `NYCDESK_HOST_EXE`/`NYCDESK_FFI_DLL`/`NYCDESK_CLIENT_EXE` 指向已有产物。
  只影响宿主侧能力，不影响被测的界面。

---

## 未验证 / 不做

- **Linux 未实机**（同上）。
- 未在 4K/HiDPI、深色系统主题下手点过（暗色 `ThemeData` 有测试，但没有真机截图）。
- 未验证真实窗口里"被控进行中"的状态条与配对码大字号显示（需要一台对端；`app_shell_test` 有
  `statusPairCode` 的 widget 断言，按 CREW 口径这算进程内证据，真机部分标 `DEFERRED`）。
- **TOFU 未做**（见第六批）：桌面端没有"不带 pin 拨通并报出对端 SPKI"的原生能力，所以
  "连上去看一眼再确认"这条路本批没有实现，也不假装测过。`signaling_dialog_test` 的文件头写明了
  ② 缺席，避免后来的人以为这里有人守着。
- **门禁不是 10/10**：dup 一项红，原因与证据在本节上面（main 自身 −319、本批 −165）。其余九道 PASS。
  这不是"待验"而是"已知红"——我没吞掉它，也没改阈值换绿。
- 未改 `native/`、未改 `apps/android/`、未改 `DOC/STATUS.md`、未改 dup 阈值/断言/基线、未 push、未开 PR。

## PR

**没有 PR，也不 push**：按 CREW.md 的「暂不同步 GitHub」，实施线程只把提交留在本地分支
`feat/NYCD-184-ycdesk-ui`，由 Captain 决定何时合进本地 main。合并建议：
`git merge --no-ff feat/NYCD-184-ycdesk-ui`（本批只在 `apps/desktop_ui/` 与 `reports/` 下有改动，
基线 main `bd53b7fe`；如果 main 之后又前进（`9cde373e` 是 NYCD-186 的 Android-only 改动，
与 `apps/desktop_ui/` 零重叠），冲突面同样只在这两个目录）。

## Needs

- **dup 这 484 点要怎么收（红在 main 上，不在本批）。** 三条路：(a) 由 NYCD-187 / NYCD-186 的合并者
  抽公共段（那十个块的清单在本节上面，跨平台 socket 与 TLS 两条最大）；(b) 开一张专门的去重单，我可以在
  得到许可后接，但它会动 `native/`（本批禁改的范围）；(c) 谁都不许做的：抬 `ratio_max` 或删断言。
  本分支其余九道门禁全绿，`flutter test` 793 通过。
- **②「连上去取服务端 SPKI 再确认」（TOFU）要不要开原生单子。** 三条路：(a) 开一张 `native/` 单子，
  给 `nycdesk_client.exe` 加"无 pin 探测"，并把已有的 `nycdesk_peer_spki_pin`（`native/ffi/nycdesk_ffi.h:391`）
  导出到 Dart 绑定；(b) 接受现状（内置配置 + 已保存 + 高级手填 + 未确认标记），自建服务器用户仍要
  想办法拿到指纹；(c) 折中——只把 FFI 那条导出到 Dart，让"已知地址、只问指纹"这一步能在桌面端做，
  不通电也能看（实际仍要拨通才拿得到，所以只有 (a) 是完整解）。
- 合并时机、以及合并后是否跑 `python tools/ci/dupcheck.py --update-baseline`（刷新 dup 棘轮基线 +
  `rules.lock.json` 重签）由 Captain/用户决定。本轮 `ratchet=stale`，不动它。
- 第三批那个推断仍待确认：「允许远程输入」现在只在设置页（`settingsAllowInputSwitch`）。若要求它留一个
  例外在被控端页，恢复一个开关即可。
- C: 上 worktree 会在收尾时删掉（`git worktree remove`，分支保留）。

## Cost

无外部费用。本机：`flutter test` 全量 3 轮（各约 2–3.5 min）+ 定点十余轮（含 5 次红证各两跑）、
门禁 2 轮、selftest 2 次、Windows debug 构建 2 次（每次 10–20 s）、5 次隔离启动截图。
第六批没有重新截图：界面变化只在信令服务器对话框内部，而对话框是模态、需要真实点击才能进——
本批的取证是 widget 级（`signaling_dialog_test` 三例 + `controlled_page_test` 接线一例），已在报告里如实区分。

## Lesson

1. **`SetWindowPos` 会撞上 `WM_GETMINMAXINFO` 的 min track size。** 应用调用
   `windowManager.setMinimumSize(900, 640)` 后，插件把 `minTrackSize` 设成 `640 × pixel_ratio`，
   于是任何"把窗口调矮"的尝试都会被夹到一个比屏幕还高的高度，截出来就少了状态栏。取证要么别动窗口，
   要么先把最小尺寸调小——**别把"夹住"当成"截图工具坏了"**。
2. **同一 `LOCALAPPDATA` 的单实例锁 + 上一条实例没死透 = 串页截图。** 第一次 logs 图拍出来是设置页，
   原因是上一个进程还在屏幕上。现在每张独立目录 + `Wait-Process` 确认退出；这与 CREW 里
   "换掉一个东西之前先证明它真的被换掉了"是同一条。
3. **"位置"不是判据，"结构"才是。** 媒体授权卡第一版按 y 序断言"在分段之外"，换分段时上面的卡
   高度一变，断言就红——它检查的不是意图。真正该问的是"它是哪一段的子孙"。
4. **`LogBuffer()` 会被 secret 门禁当成"日志调用"。** 门禁的正则是
   `(?:log|print|printf)\w*\s*\(`，而 `LogBuffer(` 正好匹配；`testWidgets(...)` 的整段函数体是
   一条跨行语句，里面再有 `PairingPage`（命中 `pairing`）就报成"把敏感值打进日志"。不是真泄漏，
   但门禁没错——修法是新增 `test/support/log_buffer_fixture.dart` 的 `memoryLogBuffer()`，
   让测试里不再出现那个构造调用；**没有**动阈值或白名单。
5. **用户在用这台机器时，不要靠"抢前台"截图。** `SetForegroundWindow` 会被前台锁拒绝（我截到过一次
   SolidWorks 的界面）；正确做法是 `PrintWindow(PW_RENDERFULLCONTENT)`，它不需要前台也不会拍进别人的窗口。
   任何"截窗口"的脚本都要先确证"前台/被拍的是我们这一个"，否则会把用户的桌面内容写进产物。
6. **dup 余量是每一条同构代码在花预算。** 两页各写一次 `AppSegmentedControl<LinkMode>` 与
   `_loadIdentity`，headroom 就从 main 的 1488 掉到 368；抽成 `LinkModeSelector` + `readOrError()` 后
   回到 603（合并前）/ 764（合并后）。
   写第二个同形块之前先问"这段是不是已经有一份了"。
7. **同一份配置别读两次。** 这一批我先给卡片加了 `bundledAddr`/`bundledPin` 两个参数，三页各自调新的
   `bundledSignalingConfig()`——配对页和设置页在 `build()` 里**一次 build 读两遍盘**（每个属性调一次），
   而且它和控制器里的 `suggestion` 是同一份数据的两个真相。查"这个值现在谁手里"之后，参数、助手、
   三页接线全部删掉，改成读 `controller.suggestion`。**加参数之前先问这句。**
9. **报"门禁绿/红"之前，先量一遍纯主树。** 并入 main 后 dup 红，第一反应是"我加了代码"；实际先量
   `328c7d2d` 那棵干净树才看清：main 自己已经 −319，本批只花 165。没有这一步，我会把别人的超支当成
   自己的、或者反过来把自己的成本藏进别人的红里（两头都是假账）。合并后的门禁结论必须**两个数**：
   `纯 main` 与 `合并后`，差值才是自己的。
8. **注释搬家会静默搬丢。** 给 `SignalingPinSource` 加文档注释时我把它插在 `SignalingSuggestion` 的注释和
   `class` 之间，结果那条注释被"吸"进 enum：enum 的注释在讲另一个类型，`SignalingSuggestion` 变成没注释。
   `flutter analyze` 不报这个（它只查悬空 doc），测试也不会红——只有人读代码才会发现。以后插注释先看
   紧邻的下一行是哪个声明。

---

## 事故：我往别人的临时目录里解包了主树（2026-12-08）

量"纯 main 的 dup"时，我第一次用的是 `git archive 328c7d2d | tar -x -C /d/CapyData/work/nycd184-maincheck`，
**这个目录名是我随手起的，但它已经存在，里面有别人的文件**（`dup_runall_now.out`、`go_vet_now.log`、
`go_test_clean.log` 之类）。解包把这些同名文件覆盖成了 main `328c7d2d` 的版本。

- 后果评估：被覆盖的只是 main 内容的副本（同名文件），别人那些 `.log`/`.out` 不在仓库里、名字不冲突，
  **没有被删**；但我无法确定对方那棵树原本是哪个提交，所以也无法还原"原样"。
- 我没有再删这个目录里的任何东西（归属不明 + 删除后果不可逆，按 CREW 的"成本不对称"一律不动）。
- 正确做法（这次之后才照做）：临时树用**唯一名字**（`nycd184-dup-check-$$`）或干脆 `git worktree add`
  到一个自己刚建的空目录，**先看目录是否为空再解包**。

## 四个数字

- 分支：`feat/NYCD-184-ycdesk-ui`，提交链 `be4b0d6b` → `29dc4dc6` → `36f134a0`（前三批，已在 main）
  → `c2debe42`（pin 批次）→ `41adbfb0`（报告）→ `cad1c17c`（并入 main `328c7d2d`）→ `ee6d741b`（复用夹具）。
  分支 head 以 `git log -1` 为准；基线 main `328c7d2d`。
- `flutter analyze`：**No issues found**
- `flutter test -j 1`：**793 通过 / 2 跳过**（并入 main 之后、最终树实测）
- `tools/ci/runall.py`：**10/10 PASS**（`secret` leaks=0、`trustpin` 0、`boundary` 0、
  `rules_guard` changed=0、`metrics` reuse=0.7144）
- `tools/ci/runall.py --selftest`：**44/44**
- dup：**20691 / 21595**（headroom **904**，`input_digest 53e1b3edb642`，`ratchet=stale`）
