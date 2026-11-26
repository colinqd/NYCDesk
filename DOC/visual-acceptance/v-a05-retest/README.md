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
notepad: class='Notepad'  rect=(0,0,1920,1080)
click point: 960,540  → 归一化 5000,5000
foreground after arrange: 0x1012E 'Shell_TrayWnd'       # 记事本没有抢到前台
```

（hwnd / pid 每次运行都不同，判据看的是「前台类名」和「前台是否变化」，不看具体句柄；
`host-final.log` 那一次记事本是 `0x1D03AC` / pid 23664。）

```bash
# ② 注入：一次会话里先点输入区，再送中文
build/win_media/nycdesk_host.exe --listen 0.0.0.0:47777 --echo-input &   # NYCDESK_INPUT_DIAG=1
build/win_media/nycdesk_host.exe 的客户端：
  click.ndjson  = MouseMove(5000,5000) + MouseButton(down) + MouseButton(up)
  text.ndjson   = Text("你好")
```

`host-final.log` 里诊断行的原文（**这是关键证据**，逐字节照抄，未换行）：

```
input_diag enabled station="WinSta0" desktop="Default" session=1 pid=34028
input_diag ev=mouse flags=0xC001 dx=32785 dy=32798 count=1 ret=1 err=0 fg=000000000001012E fg_pid=2120 fg_class="Shell_TrayWnd" fg_title="" focus=0000000000010222 cursor=960,540->960,540 input_desktop="Default"
input_diag ev=mouse flags=0x2 dx=0 dy=0 count=1 ret=1 err=0 fg=00000000001D03AC fg_pid=23664 fg_class="Notepad" fg_title="无标题 - Notepad" focus=00000000000B04CE cursor=960,540->960,540 input_desktop="Default"
input_diag ev=mouse flags=0x4 dx=0 dy=0 count=1 ret=1 err=0 fg=00000000001D03AC fg_pid=23664 fg_class="Notepad" fg_title="无标题 - Notepad" focus=00000000000B04CE cursor=960,540->960,540 input_desktop="Default"
input_diag ev=key vk=0x0 scan=0x4F60 flags=0x4 count=4 ret=4 err=0 fg=00000000001D03AC fg_pid=23664 fg_class="Notepad" fg_title="无标题 - Notepad" focus=00000000000B04CE cursor=960,540->960,540 input_desktop="Default"
```

逐条读：

1. **MouseMove**：`ret=1`，前台仍是 `Shell_TrayWnd`（`fg=0x1012E`）——记事本还没拿到焦点。
   这一行 `cursor=960,540->960,540` 没变化，因为上一轮已经把光标留在那里了（光标确实会动，
   见下面 `host-repro.log` 的实测）。
2. **MouseButton down**：`ret=1`，前台从 `Shell_TrayWnd` 变成 `Notepad`（`fg=0x1D03AC`），
   `focus=0xB04CE` 是记事本里的 RichEdit。**这就是「点击生效」的判据**。
3. **MouseButton up**：`ret=1`，前台仍是记事本。
4. **Text**：`ret=4 count=4`——「你好」两个 UTF-16 码元 × 上下各一次 = 4 条 INPUT，全部被系统收下。
   注入时前台是记事本、焦点是 RichEdit，所以字符落进了输入框。

光标真的会动（`host-repro.log`，把原始 `native-mouse.ndjson` 的两条 MouseMove 原样重放）：

```
input_diag ev=mouse flags=0xC001 dx=52421 dy=13119 count=1 ret=1 err=0 ... cursor=960,540->1535,216 ... input_desktop="Default"
input_diag ev=mouse flags=0xC001 dx=13114 dy=52416 count=1 ret=1 err=0 ... cursor=1535,216->384,863 ... input_desktop="Default"
```

两条都 `ret=1 err=0`，光标按归一化坐标（8000,2000 → 2000,8000）精确移动。

```bash
# ③ 断言：记事本真的收到了字符
python -c "…EnumChildWindows + WM_GETTEXT…"
```

```
{"hwnd": "0xB04CE", "class": "RichEditD2DPT", "text": "你好"}     # 见 notepad-text-final.json
```

窗口标题同时从 `无标题 - Notepad` 变成 `*你好 - Notepad`（`host-repro.log` 的诊断行里
`fg_title="*你好 - Notepad"`），星号表示有未保存修改。

**上屏（屏幕上真的有字）**：`final-after-click-text.png` 是注入后的整块桌面截图。对记事本编辑区
第一行做像素统计——`y=88..118` 这条带里 `y=95..107` 共 11 行有墨迹、64 个暗像素（<100 灰度）；
同一高度的右侧空白对照区是 0 个暗像素。所以不只是「控件里的字符串变了」，屏幕上也真的渲染出来了。

`input_stats applied=4`（1 次 move + 2 次 button + 1 次 text），`rejected=0`。

## 3. 「SendInput 返回成功但屏幕没反应」的定性

**结论：前台窗口不对。** 三条依据：

1. **不是 UIPI**：`ret == count`、`err=0`。UIPI 拦截时 `SendInput` 返回 0 且 `GetLastError`
   常为 `ERROR_ACCESS_DENIED`（`input_win.cpp:19-20` 的注释说的就是这条）。这里每次都返回满额。
2. **不是会话/桌面隔离**：`station="WinSta0" desktop="Default" session=1`，且每行
   `input_desktop="Default"` 与进程所在桌面一致。事件落在了正在显示的那块桌面上。
3. **不是 DPI**：归一化坐标 `5000,5000` 解出来是 `960,540`，正好是 1920×1080 的几何中心；
   而 `host-repro.log` 里归一化 `8000,2000` / `2000,8000` 解出的物理点 `1535,216` / `384,863`
   与光标实际落点逐点吻合。

**原来的 V-A-05 为什么失败**：`V-A-05-fg.log` 显示测试前 30 秒前台一直是
`0x9053C class='Chrome_WidgetWin_1' title='WorkBuddy'`，第 30.07 秒才变成 Notepad。
把 `V-A-05-host.log` 一起看，机制就清楚了：`text_rx seq=1 len=6` 是那次唯一的文本注入，
而它发生的时候前台还是 WorkBuddy。原因是**点击落到了 WorkBuddy 身上**——点击点 `960,540`
那一刻 WorkBuddy 盖在记事本上面，点下去只是把 WorkBuddy 又聚焦了一次，z 序和前台都没变；
随后注入的 Unicode 事件只进焦点窗口，于是「你好」进了 WorkBuddy，记事本自然 0 个字符。
**这不是注入后端坏了，是产品路径没走完（先点输入区、再输入）**。本轮按这个顺序重测，
点击把前台从 `Shell_TrayWnd` 切到 `Notepad`，文字就落进了记事本。

**「applied=3 但光标不动」这条不复现**：把原始脚本（`native-mouse.ndjson`，两条 MouseMove
8000,2000 → 2000,8000）原样重放，`host-repro.log` 里两条诊断行的光标字段是
`960,540->1535,216` 与 `1535,216->384,863`，都 `ret=1 err=0`，光标按归一化坐标精确移动。
原始那次观测（「停在 494,478 不动」）没有诊断日志，无法证明是注入没生效；从现在的实测看，
同一条代码路径是生效的，那次读数更可能是采样时机问题（两条 move 相隔约 1 ms，肉眼/工具很容易
采到中间态或事后被别的程序移动）。**这一条我给不出「原始读数为什么错」的确证，只能给出
「同一条路径现在确实生效」的实测**——不确定的地方如实标出来。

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

- **真机 UI 上「手指点输入框 → 键盘输入」的整链路这次没跑成**：本轮用 `nycdesk_host.exe` 自带的
  输入脚本通道（`--input-script` / `--text-script`）验证，注入路径与真机走的是同一条
  （`InputPipeline::Apply` → `WinInput::Send`）。补跑时卡在设备侧：`adb shell dumpsys power`
  报 `mWakefulness=Asleep`，`dumpsys window` 报 `isKeyguardShowing=true`，
  锁屏带安全凭据——`wm dismiss-keyguard` 之后 `isKeyguardShowing` 仍为 `true`，
  所以无法用 adb 解锁，也就无法点「连接」按钮。**需要人先解锁手机才能补跑**。当时的实测：

  ```
  $ adb -s 192.168.110.7:5555 shell dumpsys power | grep mWakefulness=
    mWakefulness=Asleep
  $ adb -s 192.168.110.7:5555 shell dumpsys window | grep isKeyguardShowing
      isKeyguardShowing=true
  $ adb -s 192.168.110.7:5555 shell wm dismiss-keyguard     # 无 PIN 的滑动锁屏才会被它解掉
  $ adb -s 192.168.110.7:5555 shell dumpsys window | grep isKeyguardShowing
      isKeyguardShowing=true
  ```
- **但「手机点击能到宿主」这一跳本来就已经被证明过**：`V-A-05-fg.log` 里前台在被点击的
  `960,540` 处一直是 WorkBuddy，说明真机的点击确实送到了宿主并落到了 WorkBuddy 窗口上——
  传输这一跳没坏，坏的是「落点窗口不对」。所以本轮在宿主侧复现点击优先（前台切到 Notepad
  再注文字）补的正是缺的那一环；真机补跑只是把同一环再走一次 UI。
- **现成的真机脚本 `collect_ime_phase.sh` 的 H 阶段不能直接当「点击优先」的证据**：它在点候选之前
  用 `focus_window.py --class-name Notepad`（`SetForegroundWindow`）把记事本置前台，绕过了
  「手机点一下 → 点击落到记事本 → 前台切换」这条产品路径。要验点击优先，得改成由手机侧的点击
  来切前台，否则验的还是「代码自己抢前台」。
- **原始那次「光标不动」的读数**：无法复原当时的前台/光标采样时机，只能证明同一条路径现在生效。
- **`arrange_windows.py` 里记事本不吃 `HWND_TOP`**：WinUI 记事本的窗口不响应
  `SetWindowPos(HWND_TOP)` 的 z 序提升（实测 `SetWindowPos` 返回 TRUE 但 z 序不变），
  所以最终用「最后创建的小窗占前台」的办法绕开，脚本里已注明。
