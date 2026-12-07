---
status: active
as_of: 2026-12-07
scope: NYCD-169 被控端「直连」区块：端口就地可改（默认 7812）、生效路径、端口占用显式失败
---

# NYCD-169 被控端「直连」区块与端口自定义

## 结论

被控页现在把两条连接方式摆成**两块并列的区块**：「直连」与「信令服务器」。

- 「直连」区块：监听端口输入（默认 **7812**，可填 1–65535，留空 = 7812）、**点「应用」写进设置**、
  当前**实际生效**端口（宿主 `port=` 报回来的真值，不是设置值）、端口不一致时的
  「端口只在下一次『允许被控』时生效」提示 + 一键 **「立即重启被控」**（断开 → 用新端口重新允许）、
  以及可整条复制的 `配对码@地址:端口`。
- 「信令服务器」区块：地址 + 一行状态（沿用 NYCD-168 的 `signaling_line.dart`）+ 是否注册。
- 宿主绑不上端口时（7812 被别的进程占着），页面写**「端口 7812 已被占用（宿主报告 IoError）」**，
  状态卡从「注册中」改成「被控端口被占用」，并给「立即重启被控」，而不是一直转圈。
- 端口语义收敛成一份：**默认 7812，范围 1–65535，`0` 不再是"自动分配"**；旧设置文件里遗留的 `0`
  读出来落到 7812。设置页那个同名字段保留，两处共用 `listen_port.dart` 的同一套常量与解析，
  并且设置页会在被控页写盘后跟上新值（否则它下一次保存会把刚写的端口冲回去）。

## 1. 根因

1. **端口只有一处入口，而且藏起来了**：端口原来只在「设置 → 高级 → 监听端口」。NYCD-168 已经把
   文案改成真实语义、也在被控页给了可复制连接串，但**改端口这件事仍然要离开当前页**：用户被控端
   正开着，会去设置里改，然后回到被控页看不到任何"还没生效"的迹象（168 只是**事后**提示不一致，
   没有就地改、也没有一键处理）。
2. **默认值跟着"0 = 由系统分配"的老语义走**：`ControlledSettings.listenPort = 0`，输入框显示 0，
   用户在端口上看到的第一个数字是一个**没有意义的值**（宿主 `--serve` 拒绝 0，实际永远落到 7812）。
   "首次安装的默认值"与"界面显示值"因此不是同一个数。
3. **宿主绑不上端口时界面没有话可说**：`--serve` 模式里 `RunHost` 监听失败只打一行 stderr
   （`native/common/src/session/host_runner.cpp:361`）然后**不退出**、退避重试；桌面壳只解析 stdout 的
   `port=`，于是 `phase` 一直停在 `starting`，状态卡写着「注册中」——用户看到的"一直转圈"，
   真相是另一个进程占着 7812。`_onExit` 的自愈重启还会把"确定性失败"再重试三次，把真话拖得更晚。
4. **两处显示同一份设置，但只有一处会更新**：设置页在 `initState` 里把端口读进 `TextEditingController`，
   之后不再看设置源。被控页写盘后，设置页仍拿着旧值；用户下次在设置页改一下配对码（配对码是
   "填满即写盘"的独立入口），就会把被控页刚写的 9000 **静默冲回 7812**。

为什么以前的修法没碰到：168 只断言「设置值 ≠ 实际值时要说出来」，没有断言「改完能一键让宿主换端口」；
`_onStderr` 从来没有人测过（它只写日志与 `lastHostError`），而 `parseHostListenFailure` 这种
"界面依赖宿主 stderr"的接线，单测里既没有夹具也没有断言。

## 2. 改了什么

| 文件 | 位置 | 内容 |
|---|---|---|
| `apps/desktop_ui/lib/src/controlled/listen_port.dart` | `:14` `kListenPortDefault`、`:17` `isValidListenPort`、`:20` `effectiveListenPort`、`:24/:30` 文案、`:36` `parseListenPort`（**空串 = 7812**，0 = 非法）、`:56` `portForAddressRows`、`:60` `kNoReportedPortNotice`、`:68` `listenPortRestartNotice`（加了「立即重启被控」）、`:88` `ListenPortFailure`、`:109` `parseHostListenFailure`、`:133` `listenPortFailureText`、`:137` `kListenPortFailureHint` | 端口的唯一口径：默认值、范围、解析、宿主 stderr 的监听失败行、冲突文案 |
| `apps/desktop_ui/lib/src/controlled/controlled_page.dart` | `:298` `_buildDirectCard`、`:454` `_applyListenPort`、`:218` 页面顺序、`:397` 冲突行、`:419` 一键重启、`:772` 地址区门禁、状态卡 `starting` 分支 | 「直连」区块（端口输入 + 应用 + 实际生效端口 + 冲突/重启）+ 信令区块标题；地址区在宿主没报端口时不给假地址；状态卡不再写「注册中」 |
| `apps/desktop_ui/lib/src/controlled/controlled_session_controller.dart` | `:211/:310` `listenPortFailure`、`:677` `restartHost`、`:898` `_onStderr` 解析、`:926` `_onExit` 短路 | 记住宿主报的监听失败；端口冲突是确定性失败，**不进自愈重启**；一键重启 = 断开 + 按当前设置重新允许 |
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart` | `:206` 默认 `kListenPortDefault`、`:349` 解析只认 1–65535 | 首次安装就是 7812；旧文件里的 0/越界回落 7812 |
| `apps/desktop_ui/lib/src/settings/settings_page.dart` | `:157` `didUpdateWidget`、`:376` 保存后回写输入框 | 同名字段跟被控页同步；留空保存后显示真正存下的 7812 |
| `apps/desktop_ui/lib/src/controlled/controlled_host.dart` | `:337` | `--listen` 统一走 `effectiveListenPort`（`kControlledServeListenPort` 并入 `kListenPortDefault`） |
| `apps/desktop_ui/lib/main.dart` | `:161`、`:260` | 兜底默认 7812；托盘打开的独立被控页也拿到 `settingsStore`（端口能改能存） |
| `apps/desktop_ui/lib/src/shell/app_shell.dart` | `:318/:333/:338` | 被控页与连接页都带上 `settingsStore`，被控页写盘后回灌壳 |
| `apps/desktop_ui/lib/src/pairing/pairing_page.dart` | `:41/:76/:641` | 连接页右上角「被控端」入口打开的页面同样能改端口 |
| `apps/desktop_ui/test/listen_port_test.dart` | 16 条（原 13） | 留空/0/范围/文案；`portForAddressRows`；冲突文案与解析；重启提示两个动作 |
| `apps/desktop_ui/test/controlled_page_test.dart` | +7 条 widget（28 条） | 两块并列 + 默认 7812；改端口写盘 + 下次生效 + 一键重启；留空=7812、0 拒绝；冲突显式失败；冲突不进自愈；`port=0` 不给假地址 |
| `apps/desktop_ui/test/settings_page_test.dart` | +2 条 | 默认显示 7812、0 被拒、清空回 7812；被控页写盘后设置页跟随 |
| `apps/desktop_ui/test/desktop_settings_test.dart` | +1 条 | 默认 7812；旧文件 `listen_port:0` → 7812 |
| `apps/desktop_ui/test/support/{fake_settings_store.dart,controlled_fakes.dart}` | 新/改 | 两页共用同一个假 store；假宿主能发 stderr、假启动器记录 `--listen` |
| `docs/ui-ia.md` | §3.2 + 规则 5–7 + §4 | 两块并列、默认 7812、冲突显式失败、没报端口不给地址 |
| `docs/desktop-settings.md` | §1 字段表 + §3 生效时机 | 字段范围/默认值/入口与生效路径 |

**没动**：`apps/android`（归 NYCD-167）、`native/`、`protocol/`、生成物、门禁阈值/基线、
`reports/stage-b-metrics.md`（门禁会重写，收尾已还原）。

## 3. 红 → 绿（原文）

### 3.1 首轮红（测试先写、实现未动）

```
test/desktop_settings_test.dart:18:46: Error: Undefined name 'kListenPortDefault'.
test/controlled_page_test.dart:27:7: Error: No named parameter with the name 'settingsStore'.
```
```
test/settings_page_test.dart:260:5
Expected: '7812'
  Actual: '0'
```

### 3.2 定向破坏（每条新断言都亲自弄红过；跑完都已还原）

| 破坏 | 被点红 | 原文 |
|---|---|---|
| `parseListenPort` 接受 0 | `输入框解析：留空 = 7812；0…` | `Expected: null / Actual: <0>` |
| 说明文案改回「留 0 = 默认端口…」 | `输入框说明与报错共用一套说法` | `Expected: contains '留空' / Actual: '留 0 = 用默认端口 7812…'` |
| `ControlledSettings.listenPort` 默认改回 0 | `默认：…默认端口 7812…`、`越界…回落默认值`、`旧设置文件里的 listen_port:0`、`监听端口：默认显示 7812` | `Expected: <7812> / Actual: <0>`（4 条同名红） |
| 设置页 `didUpdateWidget` 删掉 | `被控页改了端口后，设置页同一个字段跟着显示新值` | `Expected: '9000' / Actual: '7812'` |
| 页面默认端口改回 0（`_storedListenPort() => 0`） | `「直连」有自己的区块` | `Expected: '7812' / Actual: '0'` |
| 「应用」直接 return | `改端口 → 应用` | `Expected: not null / Actual: <null>`（`store.savedSettings` 没写） |
| `actual` 用设置值（把 9000 说成已生效） | `改端口 → 应用` | `Expected: '7812' / Actual: '9000'`（实际生效端口那一格） |
| `portForAddressRows` 原样返回 | `宿主报 port=0 / 还没报端口` | `Expected: no matching candidates / Actual: _TextWidgetFinder:<Found 1 widget with text "192.168.1.5:0">` |
| `_onStderr` 不解析监听失败 | `宿主绑不上端口` | `Bad state: No element`（找不到 `controlledPortFailure`；状态卡仍是「注册中」） |
| `_onExit` 端口冲突短路删掉 | `端口冲突导致的退出不进自愈重启` | `Expected: ControlledPhase:<failed> / Actual: <starting>`（它去重试了） |
| `restartHost` 只 `allow()` 不 `deny()` | `「立即重启被控」` | `Expected: true / Actual: <false>`（旧进程没被杀） |
| 冲突时不给一键重启（修复前状态） | `宿主绑不上端口` | `Found 0 widgets with key [<'controlledRestartHostButton'>]` |

### 3.3 绿

```
flutter test -j 1 test/listen_port_test.dart test/desktop_settings_test.dart \
  test/settings_page_test.dart test/controlled_page_test.dart test/controlled_host_arguments_test.dart
00:13 +92: All tests passed!
```

## 4. 数字（本分支实测）

| 项 | 基线（任务书 / NYCD-168 合并后） | 本分支 |
|---|---|---|
| `flutter test -j 1`（全量） | 674 通过 / 2 跳过 | **687 通过 / 2 跳过**（+13：listen_port +3、desktop_settings +1、settings_page +2、被控页 widget +7） |
| `flutter analyze` | — | **No issues found** |
| `python tools/ci/runall.py` | 10/10 | **10/10** |
| `python tools/ci/runall.py --selftest` | 44/44 | **44/44** |
| dup | — | **tokens 19786 / total 1352720，ratio 0.014627，cap 20291，headroom 505，blocks 10，files 941，input_digest `c086ab5b7d22…`**（`ratchet[stale]`：代码变更，digest 与基线 `5aec4ea84c6e` 不可比；本轮不报警，不刷基线） |

## 5. 截图（真实 Windows 窗口）

`~/.capy/drive/captain-captain/renders/NYCD-169/`：

| 文件 | 场景 | OCR 核对到的原文 |
|---|---|---|
| `被控端-直连区块-默认7812-真实窗口.png` | 首次安装/刚允许：直连区块的端口就是 7812 | `直连`、`监听端口 7812`、`实际生效端口 7812`、`192.168.110.228:7812`、`10.0.0.7:7812 局域网`、`配对码 246810`、`复制全部` |
| `被控端-改端口未生效-下次生效提示-真实窗口.png` | 设置改成 9000、宿主还在听 7812 | `监听端口 9000`、`实际生效端口 7812`、`…当前宿主还在听 7812：端口只在下一次「允许被控」时生效；请先「断开被控」再重新允许，或点「立即重启被控」一步做完`、`立即重启被控`、地址行仍是 `:7812` |
| `被控端-端口被占用-显式失败-真实窗口.png` | 宿主绑不上 7812 | `被控端口被占用`、`端口 7812 已被占用（宿主报告 IoError）`、`实际生效端口（宿主未报告端口）`、`宿主还没有报告端口…这里先不显示地址`、`信令：未启用（本次启动没挂信令，主控端只能直连）`、`立即重启被控` |

做法同 NYCD-161/168：`flutter build windows --debug -t test/_nycd169_shot.dart` → 隔离
`APPDATA`/`LOCALAPPDATA` 启动 → `PrintWindow(PW_RENDERFULLCONTENT)` → `Windows.Media.Ocr`（zh-Hans-CN）核对。
窗口 1100×1100，每张截完立刻 `Stop-Process` 自己那个 PID；**宿主是替身**（假进程发 `port=` / stderr 行，
没有起真实 `nycdesk_host.exe`，也没有向真实桌面注入任何输入）。出图入口 `test/_nycd169_shot.dart` 用完已删除。

## 6. 没做到 / 边界

1. **信令区块在 1100px 高的窗口里落在折叠线下**：截图 3（端口被占用，页面更短）同时拍到了「信令服务器」
   区块与它的状态行；截图 1/2 只拍到「直连」。widget 测试单独钉住了两块同时渲染。
2. **端口冲突的原因只有宿主报的 `Status` 名**（`IoError`）：平台层把 `WSAEADDRINUSE` / 权限失败都归到
   `IoError`（`native/win_media/socket_win.cpp:79` → `net_socket.cpp`），所以界面只照抄它，不替它编
   "被别的进程占用"以外的原因。
3. **不做"注册到信令"的开关**（用户还没拍）。
4. **真机/Android 未碰**：只动 `apps/desktop_ui` 与 `docs/`。
