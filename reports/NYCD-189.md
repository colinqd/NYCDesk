# NYCD-189 桌面端：删重复输入框与详情卡、清设置「启动」

分支 `feat/NYCD-189-desktop-cleanup`（基于 `main@9fbe49eb`），两个本地提交：
`de1140c5`（实现）+ `b2cf779d`（诊断并进日志、预览搬到设置、ui-ia 文档）。**未 push、未开 PR**（按 CREW）。
只动 `apps/desktop_ui/`、`docs/ui-ia.md`、`reports/`；没碰 `native/`、`apps/android/`、`DOC/STATUS.md`。

## Outcome

四条删除/搬迁，每条先按用户 2026-12-08 的三问判一遍：

### 1. 直连分段的 IP / 端口输入框 —— **本来就不存在，无改动**

- 现状证据：`pairing_page.dart:831` 直连分段只画 `_buildServerHistory`（被控端地址列表：行内选中/删除 +
  `pairingAddServerButton`）与配对码一格（直连 `:845`，信令那一格是 `:879`）。
  IP/端口只出现在「添加被控端」对话框里（`pairingAddServerField`，`:652`，标签 `主机:端口`），
  它是簿的**唯一创建入口**；`grep 'pairingHostField\|pairingPortField'` = 0 命中。
- 所以用户看到的「输入框 + 端口没用」在桌面上没有对应物：目标已经只从列表选，没有第二个输入框。
- **三问：必须=是（簿的唯一创建入口）；客户需要=是；缺了达不到要求=是** → **不删**。
- 与 Android 的差异如实写：Android 是「下拉 + 连接按钮在没选中时灰掉」；桌面直连还允许在配对码里写
  `码@主机:端口` 直接建条目，所以按钮保持可用（点下去没有目标时给同一句引导），没有照搬灰按钮。

### 2. 信令分段手填「服务器」—— 删

- 删：`pairingSignalingServerField` 这一格与「下面两格可以手填…」的提示（`pairingSignalingManualHint`），
  以及只为它存在的 `_signalingServerController`、`_onSignalingServersChanged`、选中项回写框的逻辑。
- 目标只剩列表选中项：`_onSubmitSignaling` 从 `servers.selectedEntry` 取地址；「码@主机:端口」仍认，
  但串里那台**必须在列表里**（否则「服务器 X 不在列表里：先在「信令服务器列表」里添加它，再选中连接」），
  没 pin 仍是 `kSignalingMissingPinReason`（`pairing_page.dart:361-431`）。
- 自动连接（`NYCDESK_AUTOCONNECT` + 信令）同样不绕过列表：`_submitSignalingTo`（`:433`）找不到条目或条目缺 pin
  就停在原地报错，不拿命令行参数替用户决定信任谁。
- **三问：必须=否（下拉已能选）；客户需要=否（重复且能被绕过列表）；缺了达不到要求=否** → 删。

### 3. 「详情」卡 —— 整张删，只留两处独家事实

逐行判「别处有没有答案」（这是本轮唯一共享的那一张卡，两个分段共用，没有各留一份）：

| 原来那一行 | 别处有没有 | 处置 |
|---|---|---|
| 连接方式 / 信令服务器（配置地址）/ 服务端 pin | 有：分段控件、列表「已选」行、行里的 pin 状态 | 删 |
| 身份来源（TOFU / 显式 pin） | 部分有：列表行只写「身份已记录（TOFU）」，显式 pin 生效时**与事实相反** | 显式 pin 时另给一行 `pairingIdentitySource`（`:839`），只在生效时出现 |
| 设备发现「未发现设备（待原生后端）」 | 常量占位 | 删 |
| 会话通道「TLS 1.3（…）」 | 常量；会话页有真实传输行 | 删 |
| 配对码格式 | 输入框 hint 已写 | 删 |
| **端点来源** | **没有** | 并进「连接日志」卡上方一行（`_buildLogBox`/`_endpointNote`，`:1089-1149`） |
| **本次通道（直连/打洞/中继）+ 服务端 pin + lookup** | **没有** | 会话控制面板「连接详情」（`control_panel.dart:479`，key `controlPanelChannel`） |
| **界面预览（模拟）** | 没有 | 设置 → 诊断（`settings_page.dart:1234`，壳接线 `app_shell.dart:393`） |

- **一条前提纠正**（已在任务措辞之外单独说明）：任务书说「把本次通道并进连接日志那一行」。桌面上
  `PairingPage.build` 一旦 `connected` 就返回 `SessionShellPage`，**连接页与它下面的连接日志在连上那一刻
  就不在了**——并进日志行等于让用户永远看不到这一项。所以它去了会话里唯一常驻的诊断块。控制面板测试两条
  （有信令信息时有这一行、直连时没有）钉住。
- 「上次失败原文」桌面**没有**这一项：失败原文只在连接卡的错误框里显示当前那一条，重试即被覆盖，不存在
  「上一次」的存储。报告这条差异，没有硬造一个。
- 端点来源的处理：原来 `_buildEndpointOrigin` 在卡里同时给「一行来源」和「恢复配置默认」按钮。按钮删掉——
  它清的是 `endpoint-user.json`，而 lib 里**没有任何写入方**（`saveUser` 只被测试调用），地址与身份现在
  分别由服务器簿/信令列表与签名 manifest 决定，这个按钮清完也没有可观察的效果。
- `LinkPlan.details` 变成死字段，一并删（`link_mode.dart`），对应两条断言随之删除（`link_mode_test.dart`）。
- **三问：必须=否；客户需要=否（重复）；缺了达不到要求=否** → 删；**端点来源/通道/预览**：必须=否，
  客户需要=是（排障），缺了达不到要求=是（排障时就查不出"拨错了对象/走了中继"）→ **保留但搬到日志与会话面板**。

### 4. 设置 → 通用 → 「启动」小节 —— 整段删

- 删：`SectionTitle('启动')` + `_buildAutostartSwitch()`（`settingsAutostartSwitch`）与未接线时的占位
  `settingsStartupUnavailable`、`_loadAutostart`/`_setAutostart`/`_autostartStatus`、设置页的 `autostart` 参数、
  `AppShell`/`NycDeskApp` 的转发。桌面本来就没有「启动后最小化」这个设置项（那是 `--autostart` 参数的行为）。
- **为什么保留 `AutostartController` 实现**：`lib/src/tray/app_tray.dart:179/201/272` 仍有托盘菜单项
  「开机自启：已开启/未开启」并引用 `AutostartStatus`；按任务书「托盘还在用就保留实现、只删 UI」处理。
  如实补一句：`main.dart` 构造 `AppTrayController` 时**从来没有把控制器交进去**，所以真实窗口里这一项今天
  本来就不出现——它是既有的悬空接线，本轮没动（属另一处入口，需 Captain 发话才删或接上）。
- `--autostart` / `NYCDESK_AUTOSTART` 与 `packaging/windows/install-autostart.ps1` 的计划任务不变；
  被控页那句「登录自启（设置 → 外观与启动）」改成「登录自启（安装脚本注册的计划任务）」，不再指向不存在的地方。
- **三问：必须=否（安装脚本注册自启）；客户需要=否（用户点名无用）；缺了达不到要求=否** → 删。

## 验证（都是本树实测）

| 项 | 结果 |
| --- | --- |
| `flutter analyze` | `No issues found!` |
| `flutter test -j 1`（Windows，全量） | **789 通过 / 2 跳过**（基线 789/2，同数；账见下） |
| WSL Linux `flutter test -j 1`（`~/nycdesk-linux`，`FETCH_HEAD=b2cf779d`） | **789 通过 / 2 跳过** |
| `python tools/ci/runall.py` | **10/10 PASS** |
| `python tools/ci/runall.py --selftest` | **44/44** |
| dup | **20546 / cap 21553**，headroom **1007**，`input_digest b89a2e5b1010`，`ratchet=stale` |

- **测试数为什么还是 789**：详情卡两条（能读出 / 可收起）并成一条「卡整张删除、事实在原地」（−1）；设置启动
  三条（未接线占位 / 开关写 Run 键 / 计划任务在管时禁用）并成一条「旧 key 全 findsNothing」（−2，开关行为仍由
  `test/autostart_test.dart` 钉住，那是控制器层，仍被托盘引用）；控制面板新增两条通道断言（+2）；设置页新增
  一条「预览在诊断里」（+1）；配对页新增/改写覆盖「串里那台不在列表 → 不发请求」「串里那台有 pin → 用它连接」
  （净 0）。合计 **789**。
- **每条删掉的旧 key 都有 findsNothing 断言**：`pairingSignalingServerField`、`pairingSignalingManualHint`
  （上面「切到信令」那条）、`pairingStaticInfo`/`pairingDetailsToggle`（「详情卡整张删除」）、
  `pairingCodeFormatTip`/`pairingFfiNoteTip`/`pairingSignalingTip`（info_tips 那条）、
  `settingsStartupSection`/`settingsStartupUnavailable`/`settingsAutostartSwitch` 与文字「登录时自动启动」
  （settings_startup 那条）。替代者写在同一用例里（分段/列表行/日志行/会话面板/设置诊断）。
- **dup 数字不可与上一轮直接比**：`input_digest` 不同（本轮 `b89a2e5b1010`，`main@9fbe49eb` 是 `6d13b02bd131`），
  按 CREW 只报「不可比」，**没有**改基线/阈值/断言。

### 真实窗口截图（隔离 APPDATA / LOCALAPPDATA，未注入输入）

`reports/assets/NYCD-189-{control-direct,control-signaling,settings}.png`

怎么截的：`flutter build windows --debug`（先按 delivery skill 建 `build/win_media`，否则 post-build 拷
`nycdesk_host.exe` 会 MSB3073）→ `Start-Process` 带隔离的 `APPDATA`/`LOCALAPPDATA` → 用本进程的
`MainWindowHandle` 调 **`PrintWindow(hwnd, hdc, PW_RENDERFULLCONTENT)`** 让窗口自己画一遍 → 保存 →
`CloseMainWindow`/`Stop-Process` 收掉。信令分段用编译期 `--dart-define=NYCDESK_INITIAL_MODE=signaling` 重建，
页签用预置 `last_tab`，**没有** `SendInput`/`keybd_event`/`mouse_event`/`SendKeys`，也没有 `PostMessage`。

OCR 回读（Windows OCR）要点：

- 直连：`连接方式`、`不经服务器，直接填对方地址`、`被控端地址`、`还没有保存的被控端…`、`添加被控端`、`配对码`、
  `默认端口与历史连接在设置里改`、`连接日志`；**没有**「服务器」格子、没有「详情」卡、操作行里没有「界面预览」。
- 信令：`信令服务器列表`（`100.27.204.28:8443 · 已固定服务端身份` / `signal.example.com:9443 · 缺 pin，不能使用`）、
  `配对码`、`连接日志`；**没有**手填服务器那一格。
- 设置：`被控端 / 主控端` 两组与配对码、画质、信令注册状态。

**已知限制（如实）**：`通用` 组在设置页折线以下，所以设置那张图只有上半页。窗口高度被系统钳到工作区
（请求 1400×2400，`GetWindowRect` 回 1400×1100）；Flutter 窗口在 UIA 里只暴露一个 `FLUTTERVIEW` pane，
**没有 ScrollPattern**（实测 `scrollables=0`），而用键鼠滚动属禁止的输入注入。删除本身由
`settingsStartupSection`/`settingsAutostartSwitch`/「登录时自动启动」三条 findsNothing 钉住（与 NYCD-184
「媒体支持卡在本图窗口高度之下」同一限制）。

## PR

无（CREW：本轮不 push、不开 PR）。分支 `feat/NYCD-189-desktop-cleanup`，head `b2cf779d`。

## Needs

1. **`docs/desktop-settings.md:86,128` 与 `docs/controlled-mode.md:120-122` 仍然写「设置页 → 登录时自动启动」
   与 Run 键开关**，本轮按 Captain 圈定范围只改了 `docs/ui-ia.md`。要不要我下一轮把这两处改成「安装脚本
   注册的计划任务」？
2. **托盘那份自启开关是悬空的**：`AppTrayController.autostart` 从来没人传进去，所以菜单项不显示。三种收尾：
   删掉托盘那一份、在 `main.dart` 把 `AutostartController()` 接进去、或者维持现状。要哪种？
3. **`ConnectScreen.fieldsFor` 对照表我判为不改**：桌面直连目标是「含端口的地址串」（列表行/添加对话框），
   `LinkField.peerAddress` 已覆盖；`peerPort` 在桌面从来不是独立控件，这张表也没有 UI 消费者。若 Android
   侧把 `peerPort` 从表里去掉，桌面同步一行即可——要不要现在就统一？
4. dup ratchet 记的是 `stale`（digest 变了）。按任务书**没有** `--update-baseline`；要在合并时一起刷新吗？

## Cost

- 单线程，无子代理；模型 deepseek-v4.1-flash-ads。
- 主要成本：Windows `flutter build windows --debug` 4 次（含一次被 `copy_runtime_deps` 挡下的失败）+
  先建 `build/win_media`（40s，`/WX` 零告警）；WSL 侧全量两次（各 ~100s）；门禁两次（68s + 51s）。
- 磁盘：worktree 约 340 MB（含 `build/`），收尾删掉；截图在 `reports/assets/`（约 155 KB）。

## Lesson

1. **任务书里的「现状」也要当场核**：本轮两条前提与代码不符（桌面没有直连 IP/端口输入框；「本次通道」并进
   连接日志会永远看不到，因为连接页在连上后被会话页替换）。两条都按代码事实改口径并写进报告，没有硬做一个
   像的。下次拿到「删掉 X」的任务，先 grep X 的 key 与渲染点，再决定动不动手。
2. **删一张卡要先列「每行别处有没有答案」**，否则会把独家排障信息一起删掉：本轮唯一没被别处覆盖的是
   端点来源、通道/信令 pin、界面预览三项，其余全是重复。反过来，列表行在显式 pin 生效时说的是 TOFU
   （与事实相反）——删卡顺手补了那一行，否则用户会对「为什么这次没有 TOFU」无从判断。
3. **「安装脚本在管」不等于「托盘没在用」**：`AutostartController` 差点被连实现一起删，`app_tray.dart`
   还引用着它。删一层的 UI 之前，`grep` 整个 lib，别只看调用链的上游。
