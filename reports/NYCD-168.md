---
status: active
as_of: 2026-12-07
scope: NYCD-168 被控端「别人怎么连我」：端口语义、地址与连接串、改端口要重启
---

# NYCD-168 被控端端口与连接串

## 结论

被控端页面现在直接给出**能整条粘进主控端的一行** `配对码@地址:端口`，每块可被局域网访问的网卡一行
（多网卡全列，不替用户挑）；没有这种地址时明说"本机没有可被局域网访问的地址，请检查网络"，不再拿
`127.0.0.1` 或空值顶上；设置里 `0` 的文案从「自动分配 / 由系统分配」改成事实——
**`0` = 用默认端口 7812**，且改端口必须重新「允许被控」才生效，被控页会在两个端口不一致时当面点出来。

**复核后补修（Captain 在第三张截图里发现）**：`信令：(未配置)（已注册）`——同一句里两个状态各自为真、组合起来是假话。
信令那一行现在是**一个状态一句话**（未启用 / 正在注册到 X / 已注册到 X / 已停止（原因）），
地址缺失时写「宿主未报告服务器地址」而不是"(未配置)"；判定与措辞统一在
`lib/src/controlled/signaling_line.dart`，被控页只负责加「信令：」前缀。角色卡那一行也改用同一份，
不再有第二处拼接。

## 1. 根因

1. **文案与行为反向**：`controlledHostArguments()` 里 `settings.listenPort > 0 ? ... : kControlledServeListenPort`
   （`controlled_host.dart:338-340`）把 `0` 落到固定 7812，因为宿主对 `--listen 0.0.0.0:0` 直接 `exit code=2`
   （2026-11-30 真机）。而设置页写的是「0 = 由系统分配（推荐）」与「0 = 自动分配」
   （`settings_page.dart` 旧 1131 / 340 行），`desktop_settings.dart:239` 的注释也写「0 = 由内核分配」。三处都在描述一条
   **宿主根本不支持的路径**，于是"端口冲突就填 0"成了必然失败的修法。
2. **界面只给碎片**：被控页把地址（`_lanAddresses.join(' / ')`）和端口分成两行、端口那一行还写死
   `copyable: false`，主控端要么手抄、要么抄出一串对方填不进去的东西。多网卡时 `' / '` 连在一起，
   用户不知道该填哪个。
3. **改端口静默失效**：端口只在 `--serve` 启动时绑定一次。设置页保存后，正在跑的宿主仍然听老端口，
   而界面上没有任何一处把"设置值"与"实际在听的值"放在一起比较，症状就是"我明明改成 9000 了，对方连不上"。

为什么以前的修法没碰到：`controlled_host_arguments_test` 只断言 `--listen` 参数串对不对（那是真值），
从来没有人把**界面文案**与那个参数串对起来测；地址行只测了"有没有这一行"。

## 2. 改了什么

| 文件 | 位置 | 内容 |
|---|---|---|
| `apps/desktop_ui/lib/src/controlled/listen_port.dart`（新） | `:12` `effectiveListenPort`、`:16` `kListenPortHelperText`、`:21` `kListenPortErrorText`、`:25` `parseListenPort`、`:41` `listenPortRestartNotice`、`:57` `formatHostPort`、`:76` `connectString`、`:95` `connectStrings`、`:110` `kNoLanAddressNotice` | 纯函数层：端口 0 的真实语义、输入校验、`主机:端口`（IPv6 加方括号）、`配对码@地址:端口`、多网卡多行 |
| `apps/desktop_ui/lib/src/controlled/controlled_page.dart` | `:546` `_buildAddressBlock`、`:600` `_addressRow`、`:650` `_buildRouteExtras`、`:45` `lanAddressProbe` 注入点 | 地址块：每块网卡一行 `地址:端口` + 单行复制 + 「复制全部」；无地址时红字明说 + 刷新按钮；「经服务器」行只在信令地址存在时出现，未注册如实写"暂时不可用"；端口不一致时给重启提示；IPv6 字面量只展示不复制 |
| `apps/desktop_ui/lib/src/controlled/controlled_session_controller.dart` | `:128` 构造参数、`:159` 字段、`:175` `configuredListenPort` | 页面读得到"设置里写的端口"（与 `qualitySummary` 同一注入风格，widget 测试可不给） |
| `apps/desktop_ui/lib/main.dart` | `:160` | 真实进程里接 `settingsStore.current.controlled.listenPort` |
| `apps/desktop_ui/lib/src/controlled/signaling_line.dart`（新） | `:11` `signalingStateWord`、`:37` `controlledSignalingLine` | 信令状态的唯一定义：四种互斥状态各一句，地址缺失时不说"(未配置)"；`controlled_page.dart` 不再有第二处「地址兜底 + 状态词」拼接 |
| `apps/desktop_ui/test/signaling_line_test.dart`（新） | 8 条 | 四种状态逐字、地址缺失、以及"任何一句里不许同时出现两个状态词"的遍历断言 |
| `apps/desktop_ui/lib/src/settings/settings_page.dart` | `:22` import、`:341` 报错、`:1132-1133` helperText/helperMaxLines、`:1242` 错误行 Key | 说明与报错都改用 `listen_port.dart` 的同一份常量；保存走 `parseListenPort` |
| `apps/desktop_ui/lib/src/settings/desktop_settings.dart` | `:239` | 注释改成真实语义（`0` = 默认端口 7812） |
| `apps/desktop_ui/test/listen_port_test.dart`（新） | 全文 13 条 | 端口 0/7812/越界/非数字、说明与报错文案（不许再出现"自动分配/由系统分配"）、IPv6 方括号、连接串格式、多行、无地址文案、重启提示 |
| `apps/desktop_ui/test/controlled_page_test.dart` | `:30` `_pumpPage(..., lanAddressProbe)`、`_captureClipboard`、五条新用例 | 多网卡复制整条串、只有回环、IPv6 只展示、改端口未生效提示、已注册信令「经服务器」 |
| `apps/desktop_ui/test/settings_page_test.dart` | `:270` | 设置页把说明文案与 `0` 的语义一起钉住；越界端口不写盘 |
| `docs/ui-ia.md` | §3.2 字段表 + 四条规则 | 被控端地址区的新形态与四条硬要求写进界面规范 |

**没动**：`apps/android`（归 NYCD-167）、`native/`、`protocol/`、生成物、`dup_baseline.json`、`rules.lock.json`。
`reports/stage-b-metrics.md` 被门禁每次重写，收尾已还原成 HEAD 版本。

## 3. 红 → 绿

**纯函数层（测试与实现同时新增，红证据靠变异）**：13 条用例，`flutter test -j 1 test/listen_port_test.dart` → `+13`。

**变异验证**（每处改坏 → 跑对应用例，必须点红；跑完还原）：

| 变异 | 被点红 | 观察到的红 |
|---|---|---|
| `kListenPortHelperText` 改回「0 = 由系统分配（推荐）…」 | `输入框说明与报错说同一件事` | `Expected: contains '7812' / Actual: '0 = 由系统分配（推荐）…'` |
| `formatHostPort` 不给 IPv6 加方括号 | `IPv6 字面量必须加方括号` + 页面 `IPv6 只展示` | `Expected '[fe80::1]:7812' / Actual 'fe80::1:7812'`；页面 `Found 0 widgets with text "[fe80::1]:7812"` |
| `connectString` 只返回配对码（丢掉 `@地址:端口`） | 页面 `多网卡：每块一张完整「地址:端口」` | `Expected '246810@192.168.1.5:7812' / Actual '246810'` |
| 无局域网地址时塞一条 `127.0.0.1` 文案 | 页面 `只有回环：明说没有…` | `Bad state: Too many elements`（`controlledNoLanAddress` 重复） |
| 页面不再渲染 `listenPortRestartNotice` | 页面 `设置里改了端口而宿主还在听老端口` | `Bad state: No element`（找不到该 Text） |
| 信令那一行拼回「地址兜底 + 状态词」两段 | 页面 `信令只有一句话一个状态` + 纯函数两条 | 复现了事故原句：`Actual: '(未配置)（已注册）'`（页面 `Actual: '信令：100.27.204.28:8443（已注册）'`） |
| 设置页报错文案回退成「（0 = 自动分配）」 | `监听端口：说明写的是真实语义` | `Expected '监听端口必须是 0–65535：0 = 用默认端口 7812…' / Actual '…（0 = 自动分配）'` |

**窗口截图**：真实 `flutter build windows` 产物 + `NYCDESK_WINDOW_MODE=normal` + 隔离
`APPDATA`/`LOCALAPPDATA`，`PrintWindow(PW_RENDERFULLCONTENT)` 截取，zh-Hans-CN OCR 逐行核对
（`192.168.110.228:7812`、`10.0.0.7:7812 局域网`、`复制全部`、`100.27.204.28:8443（已注册…不需要本机地址）`、
`…当前宿主还在听 7812…请先「断开被控」再重新允许`、`本机没有可被局域网访问的地址…请检查网络`）。
出图脚本在 `~/.capy/work/NYCD-168/{shot_entry.dart,print_window.ps1,ocr.ps1}`，`test/_nycd168_shot.dart`
用完已删除（`git status` 干净）。

## 4. 数字（本分支实测）

| 项 | 基线（pristine `9fce66df`，单独 worktree 复跑） | 本分支 |
|---|---|---|
| `flutter test -j 1` | **646 通过 / 2 跳过** | **674 通过 / 2 跳过**（+28 = 13 listen_port + 8 signaling_line + 6 被控页 widget + 1 设置页） |
| `flutter analyze` | — | **No issues** |
| `python tools/ci/runall.py` | 10/10 | **10/10** |
| dup | — | **tokens 19688 / total 1347307, ratio 0.014613, cap 20232, headroom 544, blocks 10, files 941, digest `63ad2b151c01…`**（ratchet[stale]：代码变更，digest 与基线 `5aec4ea84c6e` 不可比，按要求不刷基线） |
| `runall.py --selftest` | 44/44 | **44/44** |

顺带把同类"各自兜底再拼"的点一起收了：配对码空着时写「（未设置）」而不是空白行；端口缺失写「（宿主未报告端口）」；
接管提示里的 `端口 ?` 改成「（未报告）」。会话 pin 的「（等待证书就绪）」保留——它只在宿主已授权、
证书还没到时出现（能走到 `controlling` 必有 pin），与别的状态不共处一句。

## 5. 截图 / 渲染

`~/.capy/drive/captain-captain/renders/NYCD-168/`：

| 文件 | 场景 |
|---|---|
| `被控端-对方怎么连我-真实窗口.png` | 两块网卡各一行 `地址:端口` + 单行复制 + 「复制全部」+ 配对码 + 端口 + 会话 pin + 「经服务器」 |
| `被控端-改端口未生效-真实窗口.png` | 设置 9000 / 宿主在听 7812：红字指出两个数并要求先「断开被控」 |
| `被控端-没有局域网地址-真实窗口.png` | 只有回环：明说没有可被局域网访问的地址，地址区不给任何地址 |

三条都在同一个真实窗口（1280×1100）里：这是 `flutter test` 拿不到的那一层（真实 Flutter 桌面引擎
+ Win32 窗口 + 真实字体）。**宿主是替身**：窗口里那些 `port=` / `signaling_state` 行由假进程发出，
没有起真实 `nycdesk_host.exe`（它会在授权期间真监听、真具备注入能力，为出图启动它不划算）。
`NYCDESK_WINDOW_MODE=hidden` 截出来是全黑（`PrintWindow` 对不可见窗口无内容），所以用可见窗口，
每张截完立刻 `Stop-Process` 自己那个 PID；用户自己的桌面实例（PID 24448）全程未动，
**没有向真实桌面注入任何输入**。

## 6. 没做到 / 边界

1. **公网地址不探测**：本机没有"我是哪个公网 IP"的探测，也不做 UPnP/端口映射。界面明写
   「公网直连需要你在路由器上做端口映射，本页不探测公网地址；跨网络请让主控端走信令」，不给猜测值。
2. **IPv6 字面量只展示不可复制**：`connect_string.dart` 的 `parseServerAddress` 明确拒绝 `[` 开头的 IPv6
   字面量（端点层 host 校验不接受带冒号的值）。所以页面把它用方括号展示出来、复制按钮禁用并说明原因；
   要真正支持得同时改解析与端点层，不在本任务范围。
3. **"虚拟网卡"只按网段判**：`lan_addresses.dart` 现有口径是丢回环/APIPA/通配/组播，虚拟网卡（Hyper-V、
   VMware）如果落在 `192.168/10/172.16-31` 仍会被列出——这是刻意的（虚拟网卡也可能是对方唯一能到的路径），
   代价是某些机器上会多一条拨不通的候选。真要按网卡名过滤得先改 `lanIpv4` 的签名，会动到 NYCD-161 的测试。
4. **真机未验**：本轮没有在任何真实主控端（手机/另一台电脑）上按这个串连过，属 `DEFERRED`。三步验法：
   两台机器同局域网 → 被控端点「允许被控」→ 主控端点第一行的复制按钮，粘进「连接与配对」，应当直接连上；
   再把设置里的端口改成 9000 但不重新允许，被控页应出现红字提示。
5. **改端口提示只在被控页**：设置页只有一句"改完要重新「允许被控」才换端口"，没有做"保存后立刻重启宿主"
   这类隐式动作——重启宿主等于中断正在进行的远程控制，不该由保存按钮偷偷做。

## 7. 下一步建议

1. 合并本分支（Captain 决定时机）。分支 `feat/NYCD-168-host-endpoint`，代码提交 `5be2b65e`（基于 `9fce66df`），本地提交，未 push、未开 PR。
2. NYCD-167（Android）落地后，主控端的「连接与配对」输入框要能吃下本页产出的
   `配对码@地址:端口`（桌面端 `parseConnectInput` 已经支持；Android 侧需同规则）。
3. 若要做"改端口即生效"，正确做法是保存后提示"断开并重启被控端？"，由用户点一次，而不是自动重启。
