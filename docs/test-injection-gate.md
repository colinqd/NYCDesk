# 测试套件的真实注入门（`NYCDESK_ALLOW_INJECT`）

## 为什么有这条规则

`ctest` 是**在用户自己的工作机上**跑的，不是只在 CI 的无头会话里跑。而 `local_input_test`
的第 4 层「真实投递层」要验证 `SendInput → Raw Input → 采集器`，它在**探测阶段**就会真注入：

- 一条滚轮（`MOUSEEVENTF_WHEEL`，会滚用户当时前台窗口的内容）；
- 一对 `Left Shift`（键盘注入通道的探测，刻意选不产生字符的键）。

在无头/锁屏会话里这些会被系统拒掉（`ERROR_ACCESS_DENIED` 或 `inserted=0`），所以 CI 上看不出问题。
但在用户自己的桌面上它们会**成功**——于是每跑一次 `ctest`，用户当时的前台窗口就可能多出几个按键。

2026-11-30 的现场就是这么来的：`15:52:10.664` 的 `INJECTED Shift+A` 与跑 ctest 的时刻对得上，
用户把它当成了「远端莫名多出一个 a」的产品 bug。

## 规则

**任何往系统里真注入事件的测试/探针，默认零注入。** 判据两条，任一不满足就整层不跑（连探测也不跑）：

| 判据 | 取值 | 说明 |
|---|---|---|
| `NYCDESK_ALLOW_INJECT` | 必须是 `1` | 注入是**运维动作**：跑测试的人显式声明「这台机器现在可以被打字/滚动」。没声明 → `reason=no_allow_inject` |
| 前台窗口归属 | pid 必须是**本进程** | `GetForegroundWindow` 的 pid ≠ 本进程 → 说明有人正在用桌面，注入会落进别人的窗口 → `reason=foreground_owned_by_other` |

两条都过才允许注入；允许之后原来的会话探测（桌面身份 + 逐类试注入）与断言一条都不放宽。

## 行为

```
# 默认（没设环境变量）
INJECT_GATE=BLOCKED reason=no_allow_inject detail=<none>
REAL_RAW_INPUT=SKIPPED reason=no_allow_inject
...
SKIPPED: local_input（能力层 1~3、5 已全部通过；第 4 层真实投递未验证：注入门未开：no_allow_inject ...）
# 退出码 77 → ctest 记 **Skipped**（不是 Passed，也不是 Failed）
```

`SKIP_RETURN_CODE 77` 是 `native/win_media/CMakeLists.txt` 里给 `local_input` 设的属性。
**77 必须配这条属性**：ctest 只认这个属性，否则 77 会被记成 Failed——「护栏生效」就会表现成一片红。

要真的验投递层，先确认没人用这台机器（或者先让被测程序自己占住前台），再：

```powershell
$env:NYCDESK_ALLOW_INJECT = "1"
ctest -R local_input --output-on-failure
```

跑完把变量清掉（`Remove-Item Env:NYCDESK_ALLOW_INJECT`），别留在用户的环境里。

## 适用面（本仓库全部真注入点）

| 位置 | 性质 | 门 |
|---|---|---|
| `native/win_media/tests/local_input_test.cpp` | ctest `local_input`，探测 + 投递层真注入 | 已加（本文件描述的两条判据） |
| `tests/hil/gcad0/probe/win_capture_probe.cpp` 的 `--wake` | 手工探针，`SendInput` 一次 1 像素微动（唤醒显示合成） | 已加（同一条环境变量；未开闸打印 `WAKE=SKIPPED reason=no_allow_inject`） |
| `native/unlock_service/src/{helper_win,inject_win}.cpp` | **产品代码**（解锁时真的打口令） | 不适用：不是测试路径；它的调用方是用户显式触发的解锁动作 |
| `native/win_media/input_win.cpp` | **产品代码**（被控端注入后端） | 不适用：同上，由会话驱动 |
| `tests/native/*` | 纯逻辑 | 不注入：`SendInput` 只出现在注释与 `ToSendInputAbsolute`（坐标数学）里 |

判断方法（改完/新增测试时自查）：

```bash
grep -rn "SendInput\|keybd_event\|mouse_event" native/win_media/tests tests/ | grep -v '//'
```

凡命中且**真调用**的，必须有这条门；纯注释与命名（`ToSendInputAbsolute`）不算。

## 相关

- `docs/input-selftest.md`：CLI 侧 `--input-selftest` 的同一套规矩（环境变量开闸 + 回声门）。
  两处用**同一个** `NYCDESK_ALLOW_INJECT` 名字，理由相同：往用户桌面上打字必须由人显式同意一次。
