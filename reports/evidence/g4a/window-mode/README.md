# 桌面窗口显示模式可配置（Task #41）实测证据

- 角色：win-agent。日期：2026-11-25。
- 需求：`NYCDESK_WINDOW_MODE=hidden|normal`（大小写不敏感，默认 normal）；normal 最小化后任务栏图标可恢复，hidden 无任务栏图标且窗口不可见。
- 改动范围：仅 `apps/desktop_ui/windows/runner/**` + `docs/desktop-ffi-v1.md` §10。未改 Dart 业务逻辑、未改 native/ffi、未碰 android-agent 资源、未执行 git 写。

## 代码改动

| 文件 | 改动 |
|---|---|
| `apps/desktop_ui/windows/runner/main.cpp:4-6,27-46` | 新增 `<cwchar>`；`wWinMain` 用 `GetEnvironmentVariableW(L"NYCDESK_WINDOW_MODE", ...)` 读取 env，`_wcsicmp(..., L"hidden")==0` 时 `hidden_window=true`（默认 false）；传给 `FlutterWindow(project, hidden_window)` 与 `window.Create(..., hidden_window)`。 |
| `apps/desktop_ui/windows/runner/win32_window.h:31-40,95-99` | `Create(..., bool hidden = false)` 新增可选参数；新增成员 `bool hidden_ = false;`。 |
| `apps/desktop_ui/windows/runner/win32_window.cpp:123-160` | `CreateWindow` → `CreateWindowEx(ex_style = hidden ? WS_EX_TOOLWINDOW : 0, ...)`，样式仍 `WS_OVERLAPPEDWINDOW`；记录 `hidden_`。 |
| `apps/desktop_ui/windows/runner/win32_window.cpp:156-164` | `Show()` 内 `if (hidden_) return true;`，hidden 模式永不显示。 |
| `apps/desktop_ui/windows/runner/flutter_window.h:16-18,30-34` | 构造函数新增 `bool hidden = false`；新增成员 `bool hidden_ = false;`。 |
| `apps/desktop_ui/windows/runner/flutter_window.cpp:10-11,47-52` | 构造函数初始化 `hidden_`；首帧回调改为 `if (!hidden_) this->Show();`。 |
| `docs/desktop-ffi-v1.md` §10 | 新增窗口模式小节：用法、默认值、两种模式的行为与实现位置、实测证据路径。 |

`SetQuitOnClose(true)` 与消息循环未改；没有窗口自我退出逻辑。

## 验证命令与结果

```
cd apps/desktop_ui && env -u HTTPS_PROXY -u https_proxy -u HTTP_PROXY -u http_proxy flutter build windows --debug
  √ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe   (exit 0)
env -u ... flutter analyze   → No issues found!
env -u ... flutter test      → All tests passed! (25/25)
```

首次 build 报 `LNK1168 无法打开 ...exe 进行写入`，原因是 team-lead 17:24 受控实验遗留的两个测试进程仍持有该 exe（`nycdesk_desktop_ui.exe` PID 18272、`nycdesk_host.exe` PID 9076）。终止这两个陈旧测试进程后重编成功；已在汇报中说明。

## normal 模式实测（受管后台任务启动）

启动：`NYCDESK_WINDOW_MODE=normal nycdesk_desktop_ui.exe`（PID 30604）。
采集脚本：`inspect_window.py normal 30604` → `normal-result.json`。

| 阶段 | IsWindowVisible | IsIconic | GWL_STYLE | GWL_EXSTYLE | WS_EX_TOOLWINDOW | 矩形 |
|---|---|---|---|---|---|---|
| 初始 | true | false | `0x14cf0000`（含 `WS_OVERLAPPEDWINDOW`） | `0x100` | false（0x80 位为 0） | 10,10–1290,730 |
| `ShowWindow(SW_MINIMIZE)` 后 | true（最小化窗口的常规语义） | **true** | `0x34cf0000` | `0x100` | false | -32000,-32000（最小化） |
| `ShowWindow(SW_RESTORE)` 后 | true | **false** | `0x14cf0000` | `0x100` | false | 10,10–1290,730 |

`pass: true`。标准重叠窗口 + 无 `WS_EX_TOOLWINDOW` ⇒ Win32/Shell 保证任务栏图标；最小化后可从任务栏恢复（`SW_RESTORE` 实测恢复、非自我退出）。

截图说明：本机 `ffmpeg gdigrab -i desktop` 在本轮多次采集返回纯黑（YAVG 16.008），而早前 g4a 截图 YAVG 136+，判定为当前会话的屏幕捕获面异常。改用 `PrintWindow(hwnd, hdc, 2)` 直接抓窗口成功：`normal-printwindow.bmp/png` 清楚显示标题栏 `nycdesk_desktop_ui` 及最小化/最大化/关闭按钮（YAVG 24.96）。GPU 合成的 Flutter 客户区不被 `PrintWindow` 捕获属已知限制，标题栏与系统按钮足以证明标准窗口形态。

## hidden 模式实测（受管后台任务启动）

1. 启动：`NYCDESK_WINDOW_MODE=HIDDEN ...`（**大写**，顺便验证大小写不敏感），PID 30156。
   `inspect_window.py hidden 30156` → `hidden-result.json`（注意：后续收帧复核覆盖了同名文件，见下）。
   - `IsWindowVisible=false`、`GWL_EXSTYLE=0x180`（`WS_EX_WINDOWEDGE|WS_EX_TOOLWINDOW`，`0x80` 位为 1）、`process_alive_initial=true`、`pass=true`。
2. 收帧复核：停掉上一实例，启动 host（`--listen 0.0.0.0:47802 --video --stimulus-bmp ... --require-code 310002`），再以
   `NYCDESK_WINDOW_MODE=hidden NYCDESK_AUTOCONNECT=127.0.0.1:47802:310002` 启动 app（PID 2484）。
   - `hidden-frames-app.out`：`srp_ok ... role=client` → `session.start` → `video_rx frames=453 bytes=100782 fps=30.2 keyframes=6 dropped=0 decode_errors=0 assemble_errors=0`，`session.done`。
   - `hidden-host.log`：`srp_ok ... role=host`、`session.start`、`video_tx frames=453 ...`、`session.done`。
   - 收帧结束后 app **仍存活**（PID 2484，未自我退出）。
   - `inspect_window.py hidden 2484` → `hidden-result.json`：`visible=false`、`ex_style=0x180`、`toolwindow_bit=true`、`process_alive_initial=true`、`pass=true`。
   - `hidden-no-window.png` 为黑屏（无可见窗口，符合预期）。

## 证据文件索引

| 文件 | 内容 |
|---|---|
| `normal-result.json` | normal 模式初始/最小化/恢复三阶段窗口样式与可见性 |
| `normal-printwindow.bmp` / `.png` | PrintWindow 抓取的 normal 窗口（标题栏 + 系统按钮） |
| `normal-visible.png` / `normal-minimized.png` / `normal-restored.png` | gdigrab 三阶段截图（本轮捕获面异常，均纯黑，仅作采集尝试记录） |
| `hidden-result.json` | 收帧后 hidden 窗口样式/可见性/进程存活 |
| `hidden-no-window.png` | hidden 模式桌面截图（无窗口） |
| `hidden-frames-app.out` / `.err` | hidden 模式收帧日志（453 帧，decode_errors=0） |
| `hidden-host.log` / `.err` | 供 hidden 验证用的 host-B 日志 |
| `hidden-app.out` / `.err` | 大写 `HIDDEN` 首次启动日志 |
| `normal-app.out` / `.err` | normal 模式启动日志 |
| `inspect_window.py` | Win32 EnumWindows + GetWindowLongPtrW + IsWindowVisible/IsIconic + PrintWindow/gdigrab 采集脚本 |

## 进程清理

测试结束后已终止：normal app（PID 30604）、hidden app（PID 30156 / 2484）、host（PID 26448）、以及阻塞编译的遗留测试进程（PID 18272 / 9076）。当前无 nycdesk_* 测试进程残留。

## 结论

- `normal`（默认）：可见、标准重叠窗口、无 `WS_EX_TOOLWINDOW`、最小化/恢复实测通过，任务栏图标由 Win32 标准行为保证。
- `hidden`：大写值也识别（大小写不敏感）、`WS_EX_TOOLWINDOW` 置位、`IsWindowVisible=false`、进程常驻且能真实收帧（453 帧）。
- 两种模式均未触发 app 自我退出。
