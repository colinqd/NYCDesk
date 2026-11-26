# V-A-05 重测（点击优先）+ SendInput 诊断日志

结论：**V-A-05 判 PASS**。按产品路径（先点输入区、再输入中文）实测，鼠标点击确实把前台切到记事本，
中文确实落进了记事本的输入框。原判词「注入后端坏了」不成立；「SendInput 返回成功但屏幕没反应」
这件事的定性是**前台窗口不对**，不是 UIPI、不是桌面/会话隔离、不是 DPI。

## 1. 诊断日志（`NYCDESK_INPUT_DIAG=1`，默认关闭）

加在 `native/win_media/input_win.cpp` 的 `WinInput::Send()`（唯一 SendInput 调用点，:232）：
开关判定在 `:59`，每次调用后由 `LogInjection()`（`:122`）打一行到 stderr。

字段与它们回答的问题：

| 字段 | 回答 |
| --- | --- |
| `ret` / `err` | SendInput 返回值与 GetLastError。`ret==count` 表示系统收下了这批事件 |
| `fg` / `fg_pid` / `fg_class` / `fg_title` | 注入那一刻的前台窗口——键盘/Unicode 事件只会进焦点窗口 |
| `focus` | 前台线程的焦点控件（`GetGUIThreadInfo`），能分辨「前台对了但焦点不在输入框」 |
| `cursor=before->after` | 鼠标事件到底有没有真的动光标 |
| `station` / `desktop` / `input_desktop` | 进程所在窗口站/桌面 vs 当前输入桌面。两者不一致时事件会「成功」但落在看不见的桌面上 |
| `session` | 进程所在会话号。非交互会话（如服务会话）里 SendInput 永远不生效 |

banner 只在第一次注入时打一条（窗口站/桌面/会话不会变），每行都打 `input_desktop`（锁屏/切换会变）。
开关走环境变量而不是命令行参数：这条日志每次注入一行，接进 CLI 会变成产品接口。

```bash
NYCDESK_INPUT_DIAG=1 build/win_media/nycdesk_host.exe --listen 0.0.0.0:47777 --echo-input
```

关闭时只多一次静态 bool 判断（`input_win.cpp:239`），注入行为完全不变。

## 2. 重测：先点击，再输入

命令序列（真实执行，逐条给输出）：

```bash
# ① 布置：记事本铺满桌面（z 序最上，但**不**抢前台），前台留给别的窗口
python DOC/visual-acceptance/v-a05-retest/arrange_windows.py
```

```
窗口站/桌面: WinSta0 / Default，会话 1
previous foreground: 0x1012E class='Shell_TrayWnd'      # 前台不是记事本
notepad: 0x16038C class='Notepad'  rect=(0,0,1920,1080)
click point: 960,540  → 归一化 5000,5000
foreground after arrange: 0x1012E 'Shell_TrayWnd'       # 记事本没有抢到前台
```

```bash
# ② 注入：一次会话里先点输入区，再送中文
build/win_media/nycdesk_host.exe --listen 0.0.0.0:47777 --echo-input &   # NYCDESK_INPUT_DIAG=1
build/win_media/nycdesk_host.exe 的客户端：
  click.ndjson  = MouseMove(5000,5000) + MouseButton(down) + MouseButton(up)
  text.ndjson   = Text("你好")
```

`host-final.log` 里诊断行的原文（**这是关键证据**）：

```
input_diag enabled station="WinSta0" desktop="Default" session=1 pid=20044
input_diag ev=mouse flags=0xC001 dx=32785 dy=32798 count=1 ret=1 err=0 \
  fg=000000000001012E fg_pid=2120 fg_class="Shell_TrayWnd" fg_title="" \
  focus=0000000000010222 cursor=384,863->960,540 input_desktop="Default"
input_diag ev=mouse flags=0x2 dx=0 dy=0 count=1 ret=1 err=0 \
  fg=000000000016038C fg_pid=43992 fg_class="Notepad" fg_title="无标题 - Notepad" \
  focus=000000000017041C cursor=960,540->960,540 input_desktop="Default"
input_diag ev=mouse flags=0x4 dx=0 dy=0 count=1 ret=1 err=0 \
  fg=000000000016038C fg_pid=43992 fg_class="Notepad" fg_title="无标题 - Notepad" \
  focus=000000000017041C cursor=960,540->960,540 input_desktop="Default"
input_diag ev=key vk=0x0 scan=0x4F60 flags=0x4 count=4 ret=4 err=0 \
  fg=000000000016038C fg_pid=43992 fg_class="Notepad" fg_title="无标题 - Notepad" \
  focus=000000000017041C cursor=960,540->960,540 input_desktop="Default"
```

逐条读：

1. **MouseMove**：`ret=1`，光标 `384,863 -> 960,540`。鼠标事件真的落到了桌面上，光标真的动了。
   前台仍是 `Shell_TrayWnd`（记事本还没拿到焦点）。
2. **MouseButton down**：`ret=1`，前台从 `Shell_TrayWnd` 变成 `Notepad`（`fg=0x16038C`），
   `focus=0x17041C` 是记事本里的 RichEdit。**这就是「点击生效」的判据**。
3. **MouseButton up**：`ret=1`，前台仍是记事本。
4. **Text**：`ret=4 count=4`——「你好」两个 UTF-16 码元 × 上下各一次 = 4 条 INPUT，全部被系统收下。
   注入时前台是记事本、焦点是 RichEdit，所以字符落进了输入框。

```bash
# ③ 断言：记事本真的收到了字符
python -c "…EnumChildWindows + WM_GETTEXT…"
```

```
{"cls": "RichEditD2DPT", "text": "你好"}          # 见 notepad-text-final.json
```

窗口标题同时从 `无标题 - Notepad` 变成 `*你好 - Notepad`（`host-repro.log` 的诊断行里可见），
星号表示有未保存修改。截图：`final-after-click-text.png`。

`input_stats applied=4`（1 次 move + 2 次 button + 1 次 text），`rejected=0`。

## 3. 「SendInput 返回成功但屏幕没反应」的定性

**结论：前台窗口不对。** 三条依据：

1. **不是 UIPI**：`ret == count`、`err=0`。UIPI 拦截时 `SendInput` 返回 0 且 `GetLastError`
   常为 `ERROR_ACCESS_DENIED`（`input_win.cpp:19-20` 的注释说的就是这条）。这里每次都返回满额。
2. **不是会话/桌面隔离**：`station="WinSta0" desktop="Default" session=1`，且每行
   `input_desktop="Default"` 与进程所在桌面一致。事件落在了正在显示的那块桌面上。
3. **不是 DPI**：归一化坐标 `5000,5000` 解出来是 `960,540`，正好是 1920×1080 的几何中心；
   诊断行里光标也确实从 `384,863` 移到了 `960,540`。

**原来的 V-A-05 为什么失败**：`V-A-05-fg.log` 显示测试前 30 秒前台一直是
`0x9053C class='Chrome_WidgetWin_1' title='WorkBuddy'`，第 30.07 秒才变成 Notepad。
也就是说中文是在**前台是 WorkBuddy** 的时候注入的，Unicode 事件只进焦点窗口，所以字符进了
WorkBuddy 而不是记事本。修法就是产品路径本身：先点一下输入区再输入。

**「applied=3 但光标不动」这条不复现**：把原始脚本（`native-mouse.ndjson`，两条 MouseMove
8000,2000 → 2000,8000）原样重放，诊断行是

```
cursor=960,540->1535,216      # seq=1
cursor=1535,216->384,863      # seq=2
```

两次都 `ret=1 err=0`，光标按归一化坐标精确移动。原始那次观测（「停在 494,478 不动」）没有诊断
日志，无法证明是注入没生效；从现在的实测看，同一条代码路径是生效的，那次读数更可能是采样时机问题
（两条 move 相隔 1.1 ms，肉眼/工具很容易采到中间态或事后被别的程序移动）。**这一条我给不出
「原始读数为什么错」的确证，只能给出「同一条路径现在确实生效」的实测**——不确定的地方如实标出来。

## 4. 产物清单

| 文件 | 内容 |
| --- | --- |
| `README.md` | 本文 |
| `arrange_windows.py` | 布置前台与点击目标（记事本铺满、不抢前台） |
| `anchor_window.py` | 占前台的角落小窗（arrange 用） |
| `probe_foreground.py` | 只读：打印前台窗口与光标位置 |
| `screenshot.py` | 整块桌面截图 |
| `click.ndjson` / `text.ndjson` | 点击与中文的输入脚本 |
| `repro-mouse.ndjson` | 原始两条 MouseMove 的复现脚本 |
| `host-final.log` | 主重测的 host 日志（含诊断行） |
| `host-repro.log` | 鼠标复现的 host 日志（含诊断行） |
| `notepad-text-final.json` | 记事本 RichEdit 的 WM_GETTEXT 结果 |
| `final-after-click-text.png` | 重测后的桌面截图 |

## 5. 没做到的 / 不确定的

- **没有用真机（M2019 那台 Android）走一遍**：本轮用 `nycdesk_host.exe` + `nycdesk_host.exe`
  自带的输入脚本通道（`--input-script` / `--text-script`）验证，注入路径与真机走的是同一条
  （`InputPipeline::Apply` → `WinInput::Send`），但**真机 UI 上的点击→输入整链路没有复测**。
- **原始那次「光标不动」的读数**：无法复原当时的前台/光标采样时机，只能证明同一条路径现在生效。
- **`arrange_windows.py` 里记事本不吃 `HWND_TOP`**：WinUI 记事本的窗口不响应
  `SetWindowPos(HWND_TOP)` 的 z 序提升（实测 `SetWindowPos` 返回 TRUE 但 z 序不变），
  所以最终用「最后创建的小窗占前台」的办法绕开，脚本里已注明。
