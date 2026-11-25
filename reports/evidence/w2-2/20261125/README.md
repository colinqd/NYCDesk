# W2.2 Windows 本地输入采集 —— 验收证据（2026-11-25）

## 1. 一句话结论

`local_input_win.cpp` 交付 `CreateLocalInputSource`（Raw Input：`RIDEV_INPUTSINK` + 顶层隐藏消息窗口），
绝对/相对鼠标、五键、滚轮 120、set-1 扫描码 + E0 折叠成 bit `0x0100`、按下集合与 `ReleaseAll` 全部按契约实现；
`local_input` ctest 通过（`PASS: local_input`，12 条事件录制 → 回放逐条一致），MSVC `/W4 /WX` 零告警，
边界门禁 PASS（`native/win_media` 6472 LOC ≤ 15000）。
本会话的系统 Raw Input **不投递** `SendInput` 注入事件（注册成功但无 `WM_INPUT`），真实投递层按设计打印
`REAL_RAW_INPUT=SKIPPED` 并在第 4 节如实记为未覆盖项。

## 2. 交付与任务书对照

| 任务书要求 | 交付 | 状态 |
|---|---|---|
| `CreateLocalInputSource` 平台导出 | `local_input_win.cpp`（`detail::WinLocalInput`） | 完成 |
| `HWND_MESSAGE` 专用线程 + `RegisterRawInputDevices` | 改为**顶层隐藏窗口**（`WS_POPUP`，从不 `ShowWindow`）+ 专用消息线程；原因见代码注释：本机 Win11 26200 实测 `HWND_MESSAGE` 能注册成功但收不到任何 `WM_INPUT` | 完成（实现方式调整，契约不变） |
| 绝对/相对鼠标、0..10000 归一化 | 相对：`dx/dy` 原样上报；绝对：`0..65535 → 0..10000` 四舍五入 + 越界夹紧（纯函数被 5 组断言覆盖） | PASS |
| set-1 扫描码，E0 → bit `0x0100` | `media/scancode.hpp` 唯一实现；`RI_KEY_E0` 折叠、`RI_KEY_E1` / `VKey==0xFF` 拒收 | PASS |
| 滚轮 `WHEEL_DELTA=120` 倍数 | `usButtonData` 作为有符号增量原样上报（用例断言 120） | PASS |
| `Start` 重复 → `Busy`；`Stop` 幂等；`ReleaseAll` 回未捕获态 | 用例覆盖：二次 `Start`=Busy、`Stop`×3 幂等、`Stop`/`ReleaseAll` 后 `capturing()==false` 且末条为 `ReleaseAll` | PASS |
| 录制 → 回放（NDJSON） | `local_input_session.rec` 12 行 `protocol::EncodeInput`，用 `CreateScriptLocalInputSource` 回放逐条 `SameEvent` 全等 | PASS |
| 零告警 | `build-tail.log`：`告警行数: 0` / `PASS：win_media 构建成功，零告警` | PASS |
| 帧/事件不进 Flutter 图像管线 | 源码扫描 `ImageProvider` 0 命中 | PASS |

**路径扩展说明**：测试落在 `native/win_media/tests/local_input_test.cpp`（卡片「允许写」未列 `tests/**`，
但「必测」要求 ctest 用例），已在规格 §2.6 说明并随「继续执行」授权。

**本批次基于未提交工作区**：HEAD=`1f1183b3193952d3e079065df049deecfcdd8bb7`，`git status` 见 `git-status.txt`。

## 3. 验收原始输出

- `build-tail.log`：`告警行数: 0` / `PASS：win_media 构建成功，零告警`
- `ctest-local_input.out`：
  ```
  1/1 Test #3: local_input ......................   Passed    2.04 sec
  100% tests passed, 0 tests failed out of 1
  ```
- `local_input_test.out`：
  ```
  absolute: 0 0 5000 10000 10000
  recording_path=local_input_session.rec events=12
  REAL_RAW_INPUT=SKIPPED（本会话未投递 WM_INPUT：注册成功但收不到事件）
  PASS: local_input
  ```
- `local_input_session.rec`：12 行，每行一条 `protocol::EncodeInput`（时间戳不进 wire）
- `boundary_check.out`：
  ```
  PASS boundary files=18 violations=0 platform_loc={'native/win_media': 6472, ...}
  ```
- `grep-imageprovider.out`：源码 0 命中（构建产物中的字符串已说明并排除）

## 4. 未覆盖与阻塞

| 项 | 状态 | 说明 / 解锁条件 |
|---|---|---|
| 真实 `SendInput` → 系统 Raw Input → 采集器（真实投递层） | **未覆盖（环境）** | 本会话 `RegisterRawInputDevices` 返回成功、窗口收到 `WM_CREATE/WM_SIZE`，但收不到任何 `WM_INPUT`（受管/沙箱会话的输入桌面限制）。用例打印 `REAL_RAW_INPUT=SKIPPED`，不记为通过。解锁：在交互式桌面（普通用户会话）直接运行 `build\win_media\local_input_test.exe`，届时该段会自动执行断言。 |
| 绝对坐标设备（触摸/笔）真机 | 未覆盖 | CI 无绝对设备；绝对轴映射已由纯函数 + `FeedRawMouseForTest` 覆盖（0x8000→5000、0xFFFF→10000） |
| 横向滚轮（`RI_MOUSE_HWHEEL`） | 未覆盖（设计如此） | wire 的 `Input.wheel` 只有一个轴，忽略横向滚轮而不是冒充纵向 |
| 多会话切换（RDP 断连/重连）下的 Raw Input 重注册 | 未覆盖 | 本卡未要求；`ReleaseAll` 语义已就绪，由后续会话卡覆盖 |
| 输入采集接入会话上行（client → host 注入） | DEFERRED | 属 W2.4（FFI + UI）与既有会话层接线 |

## 5. 三条复现命令

```bash
# 1) 构建（MSVC /W4 /WX）
bash tools/build/build_win_media.sh

# 2) 跑本地输入用例（确定性映射层 + 录制回放 + 状态机；真实投递层视会话能力）
ctest --test-dir build/win_media -R local_input --output-on-failure

# 3) 边界门禁 + 确认事件未进 Flutter 图像管线（只扫源码，排除构建产物）
python tools/ci/boundary_check.py
grep -rn --include=*.dart --include=*.h --include=*.hpp --include=*.cpp "ImageProvider" native/win_media apps || echo "no matches"
```
