# 桌面被控端：GUI 入口与显式授权（COL-23）

> 状态：**已实现**（`feat/controlled-end-ui`）。原文需求见任务书 COL-23。
> 关联：`apps/desktop_ui/lib/src/controlled/*`、`apps/desktop_ui/lib/src/tray/app_tray.dart`。

## 1. 为什么被控不走 FFI

`native/ffi/nycdesk_ffi.cpp` 里 `nycdesk_listen*` 的 `config.echo_only = true` 是硬编码的，
`allow_control != 0` 直接返回 `NYCDESK_ERR_UNSUPPORTED`。这不是没做完，而是刻意的：
桌面壳作为**主控端**运行，一旦它能把键鼠注入自己的机器，「看着别人屏幕」和「被别人操作」
就只剩一个布尔值的距离。**这条线不动。**

被控走的是另一条显式路径：GUI 起一个独立的
`nycdesk_host.exe`（与 CLI 用的同一份 `host_runner`），参数只有四条：

```
--listen 0.0.0.0:0 --print-port --video --require-code <本次会话的 6 位码>
```

- 绑定 `0.0.0.0` 只发生在**这次授权存活的这段时间**里（局域网里的主控端要连得进来）；
  页面上因此同时摆出**本机地址**（`lan_addresses.dart` 探测，过滤回环/APIPA）与端口，
  对方不必自己去 `ipconfig`；
- `--require-code` 是闸门：没有码握不上手，注入后端不会收到任何消息；
- 2026-12-01（NYCD-82）起闸门变成**强制**：宿主不带 `--require-code` 又不带
  `--allow-unauthenticated` 时**拒绝启动**（exit 3），而不是像以前那样静默跳过 SRP。
  桌面壳这条路径永远带码，所以它不受影响；`--allow-unauthenticated` 是给回环自测与
  协议单测用的显式声明，产品路径不该出现；
- 注入能力只活在**这个进程**内。断开 = 杀进程 = 注入能力消失，不存在「UI 关了但还能注入」的残留。

## 2. 授权流程（一步一步）

| 步骤 | 谁发起 | 代码 | 结果 |
|---|---|---|---|
| 1 | 本机用户点「被控端」→「允许被控（开始等待连接）」，或托盘菜单「允许被控…」 | `ControlledSessionController.allow()` | 起宿主；状态 `starting → waiting` |
| 2 | 页面把 **端口 / 配对码 / 会话 pin** 摆出来 | `ControlledPage` 的值行 | 用户口头或其它渠道转给主控端 |
| 3 | 主控端连入，TLS 1.3 + SPKI pin + SRP 配对 | 宿主 | `srp_ok` → 状态 `controlling` |
| 4 | 用户点页面 / 托盘菜单的「断开被控」（两处同名） | `ControlledSessionController.deny()` | 杀宿主，端口立刻不可达，状态回 `idle` |

- **默认关闭**：`main()` 只构造状态机，不构造进程；App 启动后既不起宿主也不监听端口。
- **不持久化**：状态只在内存里，重启 App 回到 `idle`；授权也**不能**被远端唤起。
- **一条授权一条会话**：`host_runner` 服务完一条会话就退出，宿主退出即授权用尽，回到 `idle`。
  代码里没有「断开后继续等下一个」的状态，这是有意的。

## 3. 可见指示（消失 = 不知道自己被控，所以两处给，且**只给一次**）

1. **托盘图标**：同一枚 YC 字形、换底色 —— 未被控是深灰底 + 灰字形
   （`assets/tray/tray_idle.ico`），等待/被控是红底 + 白字形
   （`assets/tray/tray_controlled.ico`），tooltip 同步变化。两态的亮度差 24 倍，
   红绿色觉异常也分得出（NYCD-173）。
2. **底部状态栏的「被控」段**：全五屏常驻，词来自 `controlledPhaseLabel()`
   （全应用唯一一张表，托盘菜单与诊断叠加层也读它）。
3. **被控页**：状态卡只回答「为什么 + 下一步」（含注入条数、会话时长、会话 pin 与对端），
   **不再画状态词** —— 那一句在上面的状态栏里。

**2026-12-13 删掉的是第 2 条的前身**：原来另有一条挂在 `MaterialApp.builder` 上的
顶部常驻条（「本机已允许被控，等待控制端接入」/「本机正在被远程控制 · 已注入 N 条输入 ·
已持续 mm:ss」+「断开」）。它与底部状态栏说的是同一件事，用户在首页/被控页/主控页
看到的是同一个标识的三份拷贝。注入条数与时长搬进被控页「本次会话」那一格
（`controlledApplied` / `controlledElapsed`），断开动作留在被控页按钮与托盘菜单。

「已注入 N 条输入」来自宿主真实推送的 `input_stats applied=`，不是动画占位。

## 4. 托盘菜单

只有四项（不做设置面板）：显示主窗口 / 当前状态（只读项）/ 允许被控… 或 断开被控 /
退出 NYCDesk。允许与断开互斥：任何时刻只有一个授权入口、一个断开入口。

窗口关闭按钮 = 最小化到托盘；只有菜单「退出 NYCDesk」会真的退出。

**退出的顺序是硬要求：先 `deny()` 停被控端子进程、等它真的退出，再销毁托盘与窗口**
（`AppTrayController.quit()`）。反过来的话，GUI 先没了、宿主还在监听同一个端口，
用户会得到一个占着 7812、界面上再也看不见、也关不掉的孤儿进程——下次点「允许被控」
直接撞端口。真机验证：关窗后 `Get-Process nycdesk_host` 为空、端口不再监听。

## 5. 验收现状

| 验收项 | 结果 | 证据 |
|---|---|---|
| 1. 默认不被控、不可连接 | ✅ 二进制度 | 启动 `nycdesk_desktop_ui.exe` 后无 `nycdesk_host` 子进程，App 自身只监听 Dart VM service（Debug 构建）；无宿主时探测端口不可达 |
| 2. 显式开启后能连入并真实注入 | ⚠️ **部分**：连入/握手/注入计数已实测，**按键落到目标窗口 = DEFERRED** | 见 §6 |
| 3. 被控期间托盘与界面指示可见 | 逻辑与 widget 测试 ✅；**托盘外观 = DEFERRED**（当前会话锁屏） | `test/controlled_page_test.dart` 覆盖指示条的三种状态 |
| 4. 「断开被控」后远端立即失效 | ✅ 进程级 | 杀宿主后同一端口 `TcpClient` 立刻连不上、进程已退出 |
| 5. 重启 App 回到未授权 | ✅ 结构上（状态只在内存）+ 默认态实测 | 无落盘、无自动恢复 |
| 6. `flutter analyze` / `flutter test` | ✅ 干净 / 237 通过（基线 210 + 新增 27） | |

## 6. 未完成：GUI 交互实测（DEFERRED，锁屏）

本机验收时 `LockApp.exe` / `LogonUI.exe` 在跑（会话锁屏）。`tools/test/e2e/w_w_input_e2e.ps1`
在第一步就停：`目标窗口没拿到前台（tag=click），为免误伤其它窗口，中止`（exit 3）。
锁屏下 `SetForegroundWindow` 拿不到前台，注入的按键不可能落到目标窗口，因此：

**DEFERRED：** GUI 上「点允许 → 主控端连入 → 在 Notepad 里打出字符 → 点断开」这一段。
解锁后按下面四步验收（每步的判据都在「目标窗口自己写出的状态」，不看注入计数）：

1. 起 App：`C:\Users\DHL\.capy\work\col23\app\nycdesk_desktop_ui.exe`
   （`nycdesk_host.exe` 已在同目录；其它布局用 `NYCDESK_HOST_EXE` 指定）。
2. 点右上「被控端」→「允许被控（开始等待连接）」。判据：页面出现端口 / 6 位配对码 / 64 位 pin；
   托盘图标变红点；底部状态栏「被控」段变成「等待配对」。
3. 另起一路主控端连进来：
   `nycdesk_client.exe --host <本机LAN IP> --port <端口> --code <配对码> --peer-tls-pin <pin> --input-script <按键 NDJSON>`
   判据：宿主打印 `srp_ok`；底部状态栏「被控」段变成「正在被控」；目标窗口（Notepad 等）
   **收得到具体字符**（不是只看 `input_stats applied=`）。
4. 点被控页的「断开被控」（或托盘菜单同名项）。判据：目标窗口立即不再收到输入；同一端口
   `TcpClient` 连不上；托盘图标回到灰环；状态栏「被控」段回到「未启动」；关掉 App 重开仍是「未被控」。

## 7. 已知边界（如实写在前面）

- **会话 pin 靠本机用户转交**：GUI 把 64 位 SPKI pin 显示出来，主控端手动带上。按 PKI/端点配置
  下发身份是另一条线（`docs/endpoint-config.md`），本任务不扩。
- **`0.0.0.0` 绑定**：只在授权存活的这段时间内开放，断开即关闭；不做白名单（本任务明确不扩）。
- **托盘不可用不致命**：Linux 缺 AppIndicator 时 `tray.init()` 抛错会被吞掉并降级，
  页面与底部状态栏仍然可用（但那一台机器就没有托盘指示，属于平台限制）。

## 8. NYCD-66：完整界面与"长期驻留"（2026-11-28）

### 8.1 被控端界面补了什么

| 位置 | 内容 | 为什么 |
|---|---|---|
| 状态卡 | 阶段 + 失败原因（不改） | —— |
| 连接卡 | 配对码大字 / 端口 / 会话 pin（不改） + **对端名称、持续时长、已注入条数、帧率、码率** | 被控端唯一能回答"现在是谁连着、连了多久、画面走多少"的地方。帧率/码率来自宿主每秒一行 `video_live fps= kbps= display_id=`——只有宿主知道编码器产出，界面不猜。 |
| 设备信息 | **只在设置页通用组**（COL-249 之后本页不再画第二份） | 两页各一份时用户没法判断哪一份是权威；会话 pin 只对本次会话有效，仍在「本次会话」卡里。 |
| 日志 | **只在左侧「日志」页**（2026-12-14 用户明令：其它页面不留日志卡片）。宿主 stdout/stderr 由控制器 tee 进进程日志（NYCD-258） | 失败原因几乎总在宿主某一行里；只留一处呈现面，排障时不用在两处读同一批行、判断哪一份新。 |
| 说明块 | 关窗 / 托盘退出 / 「断开被控」三种语义 + 自启不等于授权 | 含糊一句就会留下一个还在注入的进程。 |
| 关窗说明格 | 被控进行中（在线/有会话）常驻：`当前状态：…` + 「关窗不会停止被控，退出才停止」+ 一个当场断开的动作 | 窗口一关就消失，用户很容易读成"被控停了"，而宿主还在跑。文案与动作名与托盘菜单共用一份（见 §2 步骤 4）。 |

### 8.2 长期驻留（登录自启 + 自愈）

- **登录自启**：安装脚本注册 HKCU Run 键 / 计划任务（设置页没有开关，NYCD-189）；
  安装包另注册计划任务 `NYCDesk`（AtLogOn + `RestartOnFailure`，崩溃后 1 分钟内拉回，最多 3 次）。
  两者互斥：计划任务存在时开关禁用并显示"由安装脚本管理"——同时存在会登录起两份进程。
  `--autostart` 参数让进程起来后停在托盘、不抢前台。
- **宿主自愈**：`ControlledSessionController(restart: ...)` 在宿主异常退出时于**同一条授权内**
  重启宿主，**配对码不变**（远端可照旧重连），最多 3 次，日志里留一行重启记录。
  测试与诊断默认关闭（`ControlledRestartPolicy.off`），真实进程入口显式打开。
- **自启 ≠ 授权**：自启只决定"重启后进程会不会回来"。App 每次启动都停在 idle，
  授权仍然只在内存里，必须有本机用户点一次「允许被控」。
- 脚本与装机口径：`packaging/windows/install-autostart.ps1` / `uninstall-autostart.ps1` /
  `README-autostart.md`。

### 8.3 验证现状（本次）

- 计划任务的**注册/查询/删除**在本机真跑（见 `NYCD-66`（Captain drive 里的报告））。
- **登录触发**与**崩溃后自动拉回**需要注销/等待下一个计划任务周期，构建机上标 DEFERRED，
  用户侧验证步骤写在 `README-autostart.md` 末尾。

## 9. 文件通道：桌面壳的固定目录口径（2026-12-14）

宿主侧文件通道**默认拒绝**，`--allow-file-transfer` 是唯一放行入口；桌面壳从
`controlledHostArguments()` 恒定传它。与摄像头/麦克风/输入同一哲学：界面上没有开关，
拿到配对码的人本来就能看屏幕、能操作桌面，文件读写不是更大的权限。

| 参数 | 值 | 为什么 |
|---|---|---|
| `--allow-file-transfer` | 恒传 | 不传时主控端的目录浏览与双向传输一律 `FILE_DENIED`，而界面只会显示"被控端没有开启文件通道" |
| `--browse-root` | `%USERPROFILE%`（Linux `$HOME`） | 浏览根是「对方能看的地方」，口径固定在用户主目录，不跟随宿主 CLI 的隐式缺省 |
| `--file-recv-dir` | `%USERPROFILE%\Downloads\NYCDesk-recv`（Linux `$HOME/Downloads/NYCDesk-recv`） | 接收目录是「对方能写的地方」，与用户自己的下载分开；壳在启动宿主前创建，宿主首次接收时也会创建 |

实现：`apps/desktop_ui/lib/src/controlled/controlled_host.dart` 的
`controlledFileDirectories()` 与 `controlledHostArguments()`；单测
`apps/desktop_ui/test/controlled_host_arguments_test.dart` 断言三条参数与两个目录值，
把任一条从参数表里删掉，测试必须变红。另有一条**结构护栏**：测试直接读
`native/host/main.cpp` 里 `is("--allow-*")` 的解析分支，与壳输出的 `--allow-*` 集合
做双向比对——宿主新增/删除一个授权位、或壳漏传/多传一个，都会红。

### 9.1 宿主授权参数对照（接了什么、刻意不接什么）

| 宿主参数 | 桌面壳 | 原因 |
|---|---|---|
| `--allow-input` / `--allow-camera` / `--allow-audio` | 传 | 产品默认开（用户 2026-12-10 定），界面无开关 |
| `--allow-file-transfer` | 传 | 本文件通道的唯一放行入口；不传则浏览/传输一律 `FILE_DENIED` |
| `--browse-root` / `--file-recv-dir` | 传 | 产品口径固定为用户主目录与 `Downloads\NYCDesk-recv` |
| `--send-file` | 不传 | 这是"宿主主动发一份文件"的 CLI 用法；产品里发送由主控端在会话中发起，壳不该每启一个宿主就推一个文件 |
| `--allow-unauthenticated` | 不传 | 显式声明"不认证"的回环/协议测试开关；传它等于关掉配对码/SRP 闸门 |
| `--no-input` / `--deny-media` | 不传 | 反方向调试开关，桌面壳永远不传 |
| `--camera-synthetic` / `--audio-synthetic` / `--cursor-synthetic` | 不传 | CI/取证用的合成设备与指针，产品路径不传 |

已知文档缺口（未在本单修改）：宿主 `--help` 文本没有列 `--allow-file-transfer` /
`--browse-root` / `--file-recv-dir`，命令行用户无法从帮助发现文件通道。补它要改原生
`main.cpp` 并重跑原生构建，留给下一单。

路径由 `Platform.environment` 的 `USERPROFILE` / `HOME` 拼出，不硬编码用户名；拿不到
主目录时只传 `--allow-file-transfer`，由宿主按它自己的能力决定（拿不到就如实拒绝，
不编一个"看起来能用"的路径）。

**风险声明（可直接转给用户）**：拿到配对码的人连上即可浏览该用户主目录、往 `Downloads\NYCDesk-recv` 写文件。
文件通道开启后，持有配对码并完成会话的主控端还可以读取用户从远端选中的文件。这与
「能看屏幕、能注入键鼠」是同一条信任边界，不是新增的第二条；不接受这一点只能靠不把
配对码给出去。

## 10. 宿主日志：保留最近 10 份 + 日志页过滤语义（2026-12-14，NYCD-266）

**保留策略**。每起一次宿主新建一份 `host-<时间戳>.log`，以前从没人删：2026-12-14 现场
`%LOCALAPPDATA%\NYCDesk` 下 109 份、17 MB，而且宿主异常退出后控制器还会自动重启（最多 3 次），
每重启一次就多一份。现在 `ProcessControlledHostLauncher.start()` 在起宿主**之前**清理一次，
只留最近 10 份（`kHostLogFilesKept`，唯一常量）：

- 排序按**修改时间**，一份取组内最新那个文件的 mtime。目录里还有 `host-150.log` 这类
  不带时间戳的手工命名，按名字排会把它们排到错误的一端。
- 一份 = 同一时间戳下的全部文件：`.log`、同名 `.err.log`（手动会话脚本归档）、`.log.err`
  （e2e 脚本直接重定向 stderr）。主文件先删，删不掉就整组不动——正在跑的宿主握着它的句柄，
  Windows 上会报共享冲突，这时**不杀进程、不强删**，留着下一轮再试。
- 清理失败不阻断宿主启动：记一行 `[nycdesk] host.logs keep=10 groups=… deleted=… failed=…`
  就继续。多占几 MB 与"允许被控点不动"之间，永远选前者。
- 实现与测试：`apps/desktop_ui/lib/src/controlled/host_log_retention.dart`、
  `apps/desktop_ui/test/host_log_retention_test.dart`（15 份删到 10 份、成对不剩半对、
  锁住的文件不在删除列表里且不抛）。

**日志页过滤语义**。日志页顶部「全部 / 信息 / 警告 / 错误」只影响**面板显示**与
**「复制 / 导出」的内容**；`LogBuffer` 与 `desktop-ui.log` 始终采集、落盘全部行，宿主 tee 也不受影响。
档位存在 `desktop-settings.json` 的 `logs_filter`（缺省 = 全部），重启后保持。
完整口径见 `docs/desktop-settings.md` §5.1——那里的"只改视图、不改采集"是第一位的：
过滤做进采集层会让用户切换档位的那一刻丢掉之前的证据。
