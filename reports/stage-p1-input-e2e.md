# P1-6 输入链路 E2E：loopback 真进程闭环（E4 证据）

范围：把 `InputPipeline` 接进 `RunHost`，让 host 真正持有一个注入端；用两个真进程
（`nycdesk_host.exe` + `nycdesk_client.exe`）经 TCP loopback 收发 `Input`，并对
host/client 的 stdout 逐条断言。自动化一律走 `--echo-only`（只回声/只统计，不注入），
**不会劫持本机鼠标键盘**。

## 1. 文件清单

修改：

- `native/common/src/session/host_runner.cpp`
  - `RunHost` 内构造 `input::InputPipeline`：`echo_only` 或无后端时用 `NullInputBackend`，
    否则用 `HostConfig::input`（平台层真实 `InputBackend`）。
  - 每条解码成功的 `Input` → `pipeline.Apply()` → `pipeline.Flush()`。
  - `echo_input == true` 时打印 `input_rx <wire json>`（一行一条，只含 Input 字段）。
  - Bye / 通道 Closed / 接收错误 / 3s 静默 / 正常结束都走 `pipeline.ReleaseAll(原因)`，
    并在退出前打印一行 `input_stats ...`。
- `native/host/main.cpp`
  - 新增 `--echo-only`（不创建媒体引擎，从进程层面保证不注入）。
  - `--echo-input` 在保留原「解码后再编码回发」的同时置 `config.echo_input = true`。
  - 非 `--echo-only` 时通过 `CreateMediaEngine()` + `Init()` + `engine->input()` 拿到
    真实 `InputBackend`（common 没有 `CreateInputBackend`，这是唯一入口）。
- `native/client/main.cpp`
  - `--input-selftest` 扩展为 15 条确定性事件：9 组绝对 MouseMove（x/y ∈ {0,5000,10000}）
    + A/左方向/小键盘回车各 down/up。
  - 新增 `--input-echo-wait <ms>`（默认 300），回声汇总打印 `input_echo ok:<bool> ...`。
  - 自检/回放/失焦路径结束都发 `Bye{code="input_done"}`（非空 code，host 才能按字段判别）。
- `native/common/include/nycdesk/session/host_runner.hpp`（上一轮已加，本轮沿用）
  - `echo_input` / `echo_only` / `input` 三个字段。

新增：

- `tools/test/smoke-input-e2e.ps1`
- `reports/stage-p1-input-e2e.md`（本文件）

未改：任何 `CMakeLists.txt`、`native/common/include/nycdesk/media/*`、
`native/common/include/nycdesk/crypto/*`、`native/win_media/encoder_mf.cpp`、
`native/win_media/decoder_mf.cpp`、`native/win_media/input_win.cpp`、`tools/ci/*`、
`coord/`、`DOC/`、`README.md`。

## 2. 运行方式

MSVC 环境未注入当前 shell，因此构建前先 vcvars64：

```powershell
cmd.exe /d /s /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build build\win_media --config Release'
```

（在已初始化 MSVC 环境的 shell 里就是 `cmake --build build/win_media`。）

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\test\smoke-input-e2e.ps1
```

脚本做的事：

1. 启动 `nycdesk_host.exe --listen 127.0.0.1:0 --print-port --echo-input --echo-only`，
   读第一行 `port=<N>`。
2. 启动 `nycdesk_client.exe --host 127.0.0.1 --port <N> --input-selftest --input-echo-wait 500`。
3. `Wait-Process -Timeout` 等两边结束；超时/异常用 `Stop-Process` 清理。
4. 断言 client 退出码、`input_echo` 行、host 的 15 条 `input_rx`、9 组坐标、扫描码逐条、
   `input_stats` 行；打印原始输出与 PASS/FAIL，退出码 0/1/2。

脚本用 `System.Diagnostics.Process` + 管道重定向而不是 `Start-Process -RedirectStandardOutput`：
PS 5.1 在后者模式下 `ExitCode` 恒为空（实测），会误判 client 退出码。

## 3. 构建原始输出

```text
[1/6] Building CXX object CMakeFiles\nycdesk_common.dir/D_/MyProg/NYCDesk/native/common/src/session/host_runner.cpp.obj
[2/6] Linking CXX static library nycdesk_common.lib
[3/6] Linking CXX executable mf_encode_probe.exe
[4/6] Linking CXX executable nycdesk_client.exe
[5/6] Linking CXX executable win_capture_probe.exe
[6/6] Linking CXX executable nycdesk_host.exe
```

## 4. smoke 脚本原始输出（PASS）

```text
host: pid=28080 port=56966 mode=echo-only

--- 原始输出：client stdout ---
{"echo":{"kind":"MouseMove","seq":0,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":1,"x":0,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":2,"x":0,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":3,"x":5000,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":4,"x":5000,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":5,"x":5000,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":6,"x":10000,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":7,"x":10000,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"MouseMove","seq":8,"x":10000,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":9,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":30,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":10,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":30,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":11,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":331,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":12,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":331,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":13,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":284,"modifiers":0,"display_id":0}}
{"echo":{"kind":"Key","seq":14,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":284,"modifiers":0,"display_id":0}}
{"input_selftest":{"sent":15,"echoed":15,"mismatches":0,"scale":10000,"ok":true}}
input_echo ok:true received=15 expected=15 mismatches=0

--- 原始输出：host stdout ---
port=56966
input_rx {"kind":"MouseMove","seq":0,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":1,"x":0,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":2,"x":0,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":3,"x":5000,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":4,"x":5000,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":5,"x":5000,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":6,"x":10000,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":7,"x":10000,"y":5000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"MouseMove","seq":8,"x":10000,"y":10000,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":0,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":9,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":30,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":10,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":30,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":11,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":331,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":12,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":331,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":13,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":true,"wheel":0,"scan_code":284,"modifiers":0,"display_id":0}
input_rx {"kind":"Key","seq":14,"x":0,"y":0,"dx":0,"dy":0,"button":"None","down":false,"wheel":0,"scan_code":284,"modifiers":0,"display_id":0}
input_stats applied=16 dropped_stale=0 merged_moves=0 rejected=0 release_all=1
--- 原始输出：host stderr ---
host: 已释放全部注入键（收到 Bye）

--- 判据 ---
[PASS] client_exited_in_time: exit=0
[PASS] host_exited_in_time: exit=0
[PASS] client_exit_code_0: exit=0
[PASS] client_input_echo_ok: ok=true received=15 expected=15 mismatches=0
[PASS] host_input_rx_count_15: input_rx 行数=15
[PASS] host_mouse_move_count_9: MouseMove 行数=9
[PASS] host_key_event_count_6: Key 行数=6
[PASS] host_absolute_points_9_combos: 缺失=[] 越界=[]
[PASS] host_scan_codes_match_contract: 实际=[30,true;30,false;331,true;331,false;284,true;284,false] 期望=[30,true;30,false;331,true;331,false;284,true;284,false]
[PASS] scan_code_A_0x001E: 30,true;30,false
[PASS] scan_code_Left_0x014B: 331,true;331,false
[PASS] scan_code_NumpadEnter_0x011C: 284,true;284,false
[PASS] input_stats_applied_16: applied=16
[PASS] input_stats_no_stale_or_rejected: dropped_stale=0 rejected=0
[PASS] input_stats_no_merged_moves: merged_moves=0
[PASS] input_stats_release_all_1: release_all=1

日志目录: C:\Users\DHL\AppData\Local\Temp\nycdesk-input-e2e-09da8e06873043c48fae4913cf71c777
smoke-input-e2e: PASS (16/16)
```

## 5. 判据逐条对照

| 要求 | 证据 |
| --- | --- |
| loopback 真进程闭环（host 进程 ↔ client 进程） | host `pid=28080 port=56966`；client 收到 15 条回声 `received=15 expected=15`；host 收到 15 条 `input_rx` |
| 9 组绝对坐标，x/y 比例正确 | 9 条 MouseMove 的 wire 值覆盖 `{0,5000,10000}×{0,5000,10000}` 全部组合（5000 = 0.5×10000）；`host_absolute_points_9_combos` PASS，无缺失/越界 |
| A=0x001E、←=0x014B、小键盘回车=0x011C，逐条一致 | host 原始 `scan_code` 依次为 `30,true;30,false;331,true;331,false;284,true;284,false`，与契约 §4 完全一致 |
| host 持有 `InputPipeline` 并 `Apply()` | 每条 Input 都进 `pipeline.Apply()`，`input_stats applied=16`（15 条输入 + 1 次收尾 ReleaseAll） |
| Bye/断线/关闭 → `ReleaseAll` | host stderr `已释放全部注入键（收到 Bye）`；`input_stats release_all=1` |
| 记录并打印 `InputStats` | `input_stats applied=16 dropped_stale=0 merged_moves=0 rejected=0 release_all=1` |
| `--echo-input` 打印 `input_rx`，不含敏感字段 | 15 行 `input_rx {Input 字段}`；不含配对码/密钥/密码 |
| `--echo-only` 不劫持本机键鼠 | smoke 全程使用 `--echo-only`，host 不创建媒体引擎，注入路径只走 `NullInputBackend`；测试期间光标/键盘无变化 |
| client 自检结束发 Bye 并退出 0 | client `exit=0`，`input_echo ok:true`，host 立刻按 Bye 收尾（未触发 3s 看门狗） |
| 既有 host/client 参数行为不回归 | 旧路径 `client --count 3` 仍正常：`{"client":"done","sent":3,"received":3,"ordered":true,...}`（见 §6） |
| 不改 CMake / 平台文件 / 小断言 | 本轮只改 4 个源码/脚本文件 + 本报告；构建成功 |

## 6. 回归与启动检查

### 6.1 旧回声路径（`RunClient`，host `--echo-only`）

```text
line=port=54533 port=54533
args2=--host 127.0.0.1 --port 54533 --count 3 exit=0
OUT={"client":"done","sent":3,"received":3,"ordered":true,"rtt_us":{"p50":269,"p95":294,"max":294},"reconnects":0,"timeouts":0}
ERR=
hostExited=True
HOSTOUT=input_rx {"kind":"Key","seq":0,...,"scan_code":30,...}
input_rx {"kind":"Key","seq":1,...,"scan_code":30,...}
input_rx {"kind":"Key","seq":2,...,"scan_code":30,...}
input_stats applied=4 dropped_stale=0 merged_moves=0 rejected=0 release_all=1
HOSTERR=host: 接收失败（IoError）
host: 已释放全部注入键（接收失败）
host: 退出（IoError）
```

说明：client 侧旧路径正常（3/3 有序）；host 在「对端直接 close、没有 Bye」时收到 `IoError`
属既有行为（本轮未改），仍会先 `ReleaseAll` 再退出，`input_stats` 也照常打印。

### 6.2 host 真实后端启动（不接 client，不注入）

```text
firstLineTimedOut=False
port=63147
running=True exitCode=
stderr=
```

不带 `--echo-only` 时 `CreateMediaEngine()` + `Init()` 成功，host 正常监听；因为没有 client
连接，未产生任何注入。

### 6.3 既有单测

```text
100% tests passed, 0 tests failed out of 21
```

（`ctest --test-dir build\native --output-on-failure`，含 `input_pipeline`、`keymap`。）

## 7. 未验证项与缺口

1. **真机 / 真实注入**：本轮只跑 loopback + `NullInputBackend`。真实 `SendInput` 注入路径
   代码已接（`--echo-only` 去掉即用 `engine->input()`），但为避免劫持主控键鼠**未执行**。
   手工验证命令（务必在无人使用的机器上、先确认当前前台窗口）：
   ```powershell
   build\win_media\nycdesk_host.exe --listen 127.0.0.1:0 --print-port
   # 另一个窗口：
   build\win_media\nycdesk_client.exe --host 127.0.0.1 --port <port> --input-selftest
   ```
   预期：光标依次跑到屏幕左上/中/右下等 9 个位置，前台窗口收到 A、←、小键盘回车；
   client 退出后按键全部释放（不卡键）。
2. **K40 / Android 真机**：本轮未接 Android 端，E4 只在 Windows 本机 loopback 证明。
3. **多显示器绝对坐标**：wire 只验证归一化值（0/5000/10000）。`WinInput::MouseAbsolute`
   用 `SM_*VIRTUALSCREEN` 映射到整个虚拟桌面，但「归一化值 → 实际像素落点」需要
   `GetCursorPos` 采集，本轮未做；负坐标副屏、不同 DPI 缩放未验证。
4. **真实焦点丢失**：P1 CLI 无窗口，没有真实失焦事件；`--on-focus-lost` 只是手动发一条
   `ReleaseAll` 消息。宿主收到 `InputKind::ReleaseAll` 的路径有单测，真机焦点切换未验证。
5. **3s 静默看门狗**：本轮所有会话都正常 Bye 退出，未制造「链路静默 3s」场景。
6. **移动合并的线上表现**：host 每次消息后 `Flush()`，所以本轮 `merged_moves=0`；
   「同一 tick 只下发最后一条」由 `input_pipeline_merges_moves_within_tick` 单测覆盖，
   真实渲染帧循环接入后再观察。
7. **安全层**：本轮是明文 TCP loopback，未经过 SRP/TLS；输入链路的加密与鉴权属其他批次。
