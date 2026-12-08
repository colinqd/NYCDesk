# NYCD-184 桌面端换成 ycdesk 界面与布局（Windows + Linux，同一份 Dart）

- 分支：`feat/NYCD-184-ycdesk-ui`（本地，**未 push、未开 PR**）
- 实现提交：`be4b0d6b`（rebase 到 main `bd53b7fe` 之后；本报告在其后单独提交，分支 head 以 `git log -1` 为准）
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
| `flutter test -j 1`（全量） | **774 通过 / 2 跳过**（含 main 侧 NYCD-183/185 新加的用例） |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| dup | **20593 / 21357**，headroom **764**，`input_digest c044821f7f31`，`ratchet=stale`（见下） |

dup 口径：`ratio=0.014463`、cap 21357 = 1.50% × 总 token 1423820、window 40 token、983 files。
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

**没有放松任何一条安全口径**：TLS/明文后果仍在设置页；"允许远程输入"现在**唯一**入口是
`controlledAllowInputSwitch`；配对码仍是唯一凭证；缺 pin 的信令服务器仍不可选；文件传输/摄像头/
远程解锁入口都在；媒体授权卡仍在分段之外。

---

## 「我怎么让它红过」记录

四条新断言各做了一次**故意改坏 → 跑那条用例必须红 → 还原 → 必须绿**的实验（脚本跑完即删，
只碰 `lib/`，不留在仓库）。实测输出（`rc` 是 `flutter test` 退出码）：

| 断言 | 我改坏了什么 | 结果 |
| --- | --- | --- |
| A `theme_tokens_test`: 页面层不许有 `Color(0x…)` | 在 `logs_page.dart` 插入 `const Color leak = Color(0xFF123456)` | 改坏后 rc=1（红，期望）；还原后 rc=0 |
| B `settings_layout_test`「去重」 | 把已搬走的 `Switch(key: settingsAllowInputSwitch)` 塞回设置页主控端组 | 改坏后 rc=1；还原后 rc=0 |
| C `app_shell_test`「侧栏五项」 | 交换侧栏"角色选择"与"被控端"两项 | 改坏后 rc=1；还原后 rc=0 |
| D `controlled_page_test`「媒体授权卡在分段之外」 | 把 `_buildMediaCard(context)` 塞进 `controlledDirectCard` 的 children | 改坏后 rc=1；还原后 rc=0 |

另外，D 的第一版断言（换分段后这张卡的屏幕矩形必须一模一样）**是我自己写红过的**：实测
`Rect.fromLTRB(110,768,1090,1082)` → `(110,666,1090,980)`，位移 102px，因为上面的「连接方式」卡
换分段后高度变了。那次红证明了"y 序"这条判据从一开始就在检查错的东西，才改成结构断言。

---

## 真实窗口截图（隔离 APPDATA / LOCALAPPDATA，未注入输入）

产物：`reports/assets/NYCD-184-{role,controlled,control-signaling,settings,logs}.png`
（drive 另存 `renders/NYCD-184/`）。

**怎么截的**：`flutter build windows --debug` → `Start-Process` 带隔离的 `APPDATA`/`LOCALAPPDATA`
→ `EnumWindows` 找本进程的 `FLUTTER_RUNNER_WIN32_WINDOW` → `SetForegroundWindow` →
`GetWindowRect` + `CopyFromScreen` 截窗口矩形 → `Wait-Process` 确认进程真的退出。
**没有** `SendInput`/`keybd_event`/`mouse_event`/`SendKeys`，也没有对任何窗口 `PostMessage` 点击：
页签靠预置 `%APPDATA%\nycdesk\desktop-settings.json` 的 `last_tab`，主控端页的信令分段靠
`--dart-define=NYCDESK_INITIAL_MODE=signaling` 重新构建一次（编译期常量，发布包里没有值）。

**每张都做了 OCR 回读**（Windows OCR，2× 放大后识别，读回文本存 `~/.capy/work/NYCD-184/shot/out/*.txt`）：

- `NYCD-184-role.png`：品牌条 `NYCDesk / NY`；侧栏 `角色选择 / 被控 / 主控 / 日志`；
  状态栏 `本机不监听任何口`、`连接 未连接 · 被控未启动`；hero `NYCDesk` + `安全、高效的远程桌面控制工具`；
  两张角色卡 `主控端 / 被控端` 与各自一句说明；`v1.0.0`。
- `NYCD-184-controlled.png`：`被控端`、`允许被控（开始等待连接）`、`要先在「设置」里设定 6 位配对码——它是唯一的进门凭证`、
  设备信息（设备 ID/指纹/密钥容器）、`连接方式`、`直连/信令服务器`、`两条路同时成立，下面的分段只切换哪一组设置（不是二选一）`、
  `信令服务器`卡。
- `NYCD-184-control-signaling.png`：`主控端`、本机设备、`连接方式`（信令段选中 → `经服务器找到对方`）、
  `信令服务器列表` + `＋添加服务器` + `下面两格可以手填；手填的服务器盖上面的选择`、`服务器/配对码`、`连接`、
  `默认端口与历史连接在设置里改`。
- `NYCD-184-settings.png`：`被控端`组——配对码、`监听口 7812`、`在被控端页改（改完要重启被控）`、
  `会话通道使用 TLS` + `关闭意味着媒体与输入在网络上明文传输`、`允许远程输入、摄像头、麦克风在被控端页的「媒体授权」卡里改…`、
  画面质量（清晰推荐/均衡/自定义高级、`当前生效：不缩放 · 码率不限 · 30 fps`、`高级：帧率/码率/最大宽度/捕获源`）、
  `信令服务器模式`与注册状态。
- `NYCD-184-logs.png`：`错误 / 复制 / 导出 / 最近 3 行 / 打开日志目录`、日志正文
  （`[nycdesk] 信令：缺少信令（缺 signaling.json）`、`[nycdesk] 托盘可用=true`）。

**已知限制（如实写）**

- 屏幕工作区 1920×1032，而应用把窗口高度夹到 1100（`window_manager` 的 `WM_GETMINMAXINFO` 用
  `setMinimumSize(900,640)` × DPR 算出来的 min track size），一旦 `SetWindowPos` 就会被夹住并裁掉底部状态栏。
  所以五张都按应用自己的初始尺寸 **1280×820** 截，**窗口以下的内容（例如被控端页的媒体授权卡、设置页
  主控端/信令服务器/通用三组）不在图里**——它们在 widget 测试里有断言，但没进截图。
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
- 未改 `native/`、未改 `apps/android/`、未改 `DOC/STATUS.md`、未改 dup 阈值/断言/基线、未 push、未开 PR。

## PR

**没有 PR，也不 push**：按 CREW.md 的「暂不同步 GitHub」，实施线程只把提交留在本地分支
`feat/NYCD-184-ycdesk-ui`，由 Captain 决定何时合进本地 main。合并建议：
`git merge --no-ff feat/NYCD-184-ycdesk-ui`（本批只在 `apps/desktop_ui/` 与 `reports/` 下有改动，
与 main `522db426` 无重叠冲突；如果 main 之后又前进，冲突面同样只在这两个目录）。

## Needs

- 合并时机、以及合并后是否跑 `python tools/ci/dupcheck.py --update-baseline`（刷新 dup 棘轮基线 +
  `rules.lock.json` 重签）由 Captain/用户决定。本轮 `ratchet=stale`，不动它。
- C: 上 worktree 会在收尾时删掉（`git worktree remove`，分支保留）。

## Cost

无外部费用。本机：`flutter test` 全量 2 轮（各约 2–2.5 min）+ 定点若干轮、门禁 2 轮、selftest 2 次、
Windows debug 构建 2 次（每次 10–20 s）、5 次隔离启动截图。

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
4. **dup 余量是每一条同构代码在花预算。** 两页各写一次 `AppSegmentedControl<LinkMode>` 与
   `_loadIdentity`，headroom 就从 main 的 1488 掉到 368；抽成 `LinkModeSelector` + `readOrError()` 后
   回到 603（合并前）/ 764（合并后）。
   写第二个同形块之前先问"这段是不是已经有一份了"。

---

## 四个数字

- 分支：`feat/NYCD-184-ycdesk-ui`，实现提交 `be4b0d6b`（基线 main `bd53b7fe`；本报告在其后单独提交，
  分支 head 以 `git log -1` 为准）
- `flutter test -j 1`：**774 通过 / 2 跳过**
- `tools/ci/runall.py`：**10/10**
- `tools/ci/runall.py --selftest`：**44/44**
- dup：**20593 / 21357**（headroom **764**，`input_digest c044821f7f31`，`ratchet=stale`）
