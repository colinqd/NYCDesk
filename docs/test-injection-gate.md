# 测试与工具不许向用户桌面注入输入（2026-11-30 定，2026-12-01 补齐 CLI）

## 规则

**`native/win_media/tests`、`tests/`、`tools/` 下的任何代码都不许调用 `SendInput` /
`keybd_event` / `mouse_event` / `SendKeys`。** 不是「加闸门默认关」，是**不得存在**。

理由不是洁癖：`ctest` 跑在**用户自己的工作机**上。一条「默认关闭、开个环境变量才跑」的注入路径，
在用户机器上只要有人误开一次、或者某个脚本替你设了那个变量，就会再往他正在打字的窗口里打进去一个字。
一个默认关闭的坏路径仍然是坏路径——所以 2026-11-30 我们把它**删掉**了，而不是继续加条件。

要验注入链路，用假后端（`FeedRawMouseForTest` / `FeedRawKeyboardForTest`、`FakeInputBackend`）。
要验真实投递，只能在**用户同意的窗口**里手工做，验收证据是全局钩子日志零注入，不是测试变绿。

## 2026-11-30 删掉了什么

| 位置 | 删掉的 | 为什么 |
|---|---|---|
| `native/win_media/tests/local_input_test.cpp` | 整条「真实投递层」：`SessionProbe`/`QuerySessionProbe`、`InjectionProbe`/`ProbeInjection`、`SendOne`、`SendMouseMoveRelative`/`SendWheel`/`SendKeyScan`、`WaitUntil`、环境能力门与 77 退出（约 380 行） | 它的**能力探测本身**就会真注入一条滚轮（会滚用户前台窗口的内容）加一对 `Left Shift`。15:52 与 16:24 两次 `a` / `Shift+A` 都落在用户正在打字的 Capy 窗口里 |
| `native/win_media/CMakeLists.txt` | `set_tests_properties(local_input PROPERTIES SKIP_RETURN_CODE 77)` 与「无头会话跳过」那段说明 | 没有注入层之后不再有「环境不支持」这种跳过，`local_input` 正常 `Passed` |
| `tests/hil/gcad0/probe/win_capture_probe.cpp` | `--wake` 开关与 `WakeDisplay()`（一次 1 像素鼠标微动 + `ES_DISPLAY_REQUIRED`） | 唤醒效应无法用假输入替代，按「做不到就删掉这个开关」处理；显示器休眠时请直接看 `--diagnose` 输出判断，而不是靠一次微动把它叫醒 |

删掉的两层**不是**没被别的东西覆盖：映射、状态机、录放一致性全部由假后端断言；`local_input`
仍然覆盖 `Start/Stop/ReleaseAll`、「停止后不再回调」。

## 自查（改完测试/工具就跑这一条）

```bash
grep -rn "SendInput\|keybd_event\|mouse_event" native/win_media/tests tests tools
```

期望输出是**空**。（`grep` 会命中 `tests/native/display_map_test.cpp` 里的
`ToSendInputAbsolute` 这类**纯数学函数名**，它是「归一化到 0..65535」的换算，不调用任何注入 API；
命中它属于命名噪声，不算违规。）

产品代码不在此列：`native/win_media/input_win.cpp`（被控端注入后端）与
`native/unlock_service/{inject_win,helper_win}.cpp`（解锁时真打口令）是**产品能力**，保留；
但它们必须有显式入口与闸门，并且在文档里写清什么情况下闸门会被绕过。

被控端的注入闸门现在是两道，缺一不注入：宿主 CLI 的 `--allow-input`（显式授权，默认拒绝；宿主级的
`NYCDESK_ALLOW_INJECT` 判定 2026-12-01 已删除），以及平台层 `WinInput::Send()` 里对进程环境
`NYCDESK_ALLOW_INJECT=1` 的判定（`native/common/src/session/inject_gate.cpp`，收敛后只剩这一处在用）。
桌面壳走被控模式时由 `controlled_host.dart` 两样一起给
（用户关掉「允许远程输入」就两样都不给）。`--echo-only` 的测试宿主根本不创建输入后端。

## 2026-12-01 补齐：CLI 侧也删了

上一版留了一个例外：`nycdesk_client --input-selftest`（产品 CLI 的一次性自检）靠 `NYCDESK_ALLOW_INJECT=1`
加「对端必须有回声」两道闸门活着。它固定发 **9 条绝对 MouseMove + scan 0x1E（`A`）+ 左方向 + 小键盘回车**，
也就是说：**这是仓库里唯一会往当前焦点窗口打出一个 `a` 的入口**，而用户报的正是「莫名其妙多一个 a」。
「加了两道闸门」不等于「它不是注入路径」——闸门由人打开，而事故不需要两次。

| 位置 | 删掉的 | 为什么 |
|---|---|---|
| `native/client/main.cpp` | `--input-selftest`、`--input-echo-wait`、`SendSelftest`（含固定的 `A`/左方向/小键盘回车载荷）、它的环境闸门与 `exit 3` 映射 | 唯一会打出一个 `a` 的入口；加闸门留着的坏路径仍然是坏路径 |
| `tools/test/smoke-input-e2e.ps1` | 整个脚本 | 只服务 `--input-selftest`；而且自 2026-11-30 起本来就跑不动（没设 `NYCDESK_ALLOW_INJECT` → 客户端 `exit 2`） |
| `tools/test/smoke-relay-e2e.sh` | 整个脚本 | 同上（中继路径下的同一套自检断言） |
| `tools/lan-test/a4-cross-runner.ps1` | 整个脚本 | 同上（跨机方向） |
| `tools/test/matrix/run_matrix.ps1` | 输入段（第 3 段）与它的证据文件命名 | 它调的就是上面那个脚本。矩阵现在**不再声明**覆盖输入通道 |
| `docs/input-selftest.md` | 整个文件 | 描述的是一个已不存在的开关 |

留下的输入通道验收，只有三处是**不会注入**的：native 单测（假后端，零 OS 调用）、
`--input-script` / `--text-script` 对 `host --echo-input --echo-only` 的手动回放（回声宿主没有注入后端），
以及 `host_parent_gone`（ctest）：它起一个真的验收宿主进程、接一条真 SRP 会话，注入后端换成一个
**只记账不注入**的实现（`tests/support/recording_input_backend.hpp`），断言的落点是"哪个扫描码被
`ReleaseAll` 抬起"——比注入计数强（那是 NYCD-21 的假绿形态），但**仍然不是** `SendInput` 的真实投递。
`--input-script` / `--text-script` 仍要求 `NYCDESK_ALLOW_INJECT=1`：它们能对**真实**宿主发键，
这是它比自检更宽的一面，后续要么一起删、要么换成「只发给回声宿主」的事实闸门（报 Captain 待定）。

## 相关
- 事故链：2026-11-30 的「幽灵 a」绕了五轮（bench → SYSTEM 服务 → 托盘脚本 → ctest 真实投递层 →
  Android 注册失败），每一轮都在处理表面。**同一个症状第二次出现时，停止打补丁，回头做归因。**
