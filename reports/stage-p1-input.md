# P1-6 输入通道：common 策略层与会话接线

范围：输入策略层（seq/合并/释放）、VK→扫描码兼容表、`input_win` 的 ReleaseAll 收紧、
host 会话关闭路径、client 的三个输入联调入口、单测与 100 条回放夹具。
真机端到端（client→host 注入）按计划留到批次 2。

## 1. 文件清单

新增：

- `native/common/include/nycdesk/input/input_pipeline.hpp`
- `native/common/src/input/input_pipeline.cpp`
- `native/common/include/nycdesk/input/keymap.hpp`
- `native/common/src/input/keymap.cpp`
- `tests/native/input_pipeline_test.cpp`（suite 前缀 `input_pipeline_`）
- `tests/native/keymap_test.cpp`（suite 前缀 `keymap_`）
- `tests/hil/gcad0/input_replay.ndjson`（100 行，seq 0–99）
- `reports/stage-p1-input.md`（本文件）

修改：

- `native/win_media/input_win.cpp`（ReleaseAll 增加 `GetAsyncKeyState` 只读核对）
- `native/common/include/nycdesk/session/host_runner.hpp`（`HostConfig::input`）
- `native/common/src/session/host_runner.cpp`（Bye / Closed / 3s 静默 → ReleaseAll）
- `native/client/main.cpp`（`--input-selftest` / `--input-script` / `--on-focus-lost`）

未改：任何 `CMakeLists.txt`、`coord/`、`native/common/include/nycdesk/media/*`、
`win_media` 的编码/采集/显示/socket、`tools/ci/*`、`native/host/main.cpp`。

## 2. 约定 → 证据

| 约定 | 实现 | 证据 |
| --- | --- | --- |
| 扫描码唯一权威 = contracts.md §4 | 全部策略/表/测试用 `ScanCode` 的 `0x00xx`/`0x01xx` 记法，位规则只走 `media/scancode.hpp` | `keymap_contract_examples`：A=0x001E、左=0x014B、小键盘回车=0x011C；`input_pipeline_contract_scancodes` |
| `0x1E00` 等「扩展位放高字节」必须拒收 | `ValidateScanCode` 包装 `IsValidScanCode`；pipeline 注入前再校验一次 | `keymap_rejects_illegal_layouts`（0x1E00/0xE04B/0xE11C/0x024B/0x0000/0x0100）、`input_pipeline_rejects_high_byte_extended` |
| seq 回退/重复 → `dropped_stale++`，256 条消息窗口 | `InputPipeline::AcceptSequence`（4×u64 位图 + seq_max，TCP 有序流下回退一律丢弃；不碰 crypto 的 replay_window） | `input_pipeline_drops_stale_sequences`：重放 109/108/107 后 `dropped_stale=3`，再插队 seq=50 → 4 |
| 同一周期多条 MouseMove 只下发最后一条，计 `merged_moves` | `ApplyMove` 同 `Clock::NowUs()` 覆盖 pending；`Flush`/非移动事件先落地 | `input_pipeline_merges_moves_within_tick`：3 条 → 1 次 `MouseAbsolute`、`merged_moves=2`；推进时钟后再发 → 2 次 |
| Button/Wheel/Key 绝不合并 | 分支直接下发，不经过 pending | `input_pipeline_buttons_never_merge`（down/up/down 顺序不变）、`input_pipeline_wheel_passthrough` |
| `protocol::Input` 所有 kind 覆盖，未知 kind 拒收 | `switch` 覆盖 5 个枚举；`rejected++` + InvalidArgument | `input_pipeline_rejects_unknown_kind`、`input_pipeline_rejects_none_button` |
| 只依赖 `InputBackend` + `Clock`，可单测 | 无 OS 调用；`FakeInputBackend` + `FakeClock` | 两套单测全绿（见 §3） |
| ReleaseAll 覆盖本实例按过的键 + 修饰键 + 鼠标键，只读核对 | `ReleaseAll` 遍历 `pressed_keys_`/5 个鼠标键；`IsScanCodeStillDown` / `IsVirtualKeyStillDown` 用 `GetAsyncKeyState` 只读；不在按下状态则只清本地记录、不发 KEYUP；修饰键在 `SyncModifier` 内同样处理 | MSVC `/W4 /WX` 编译通过；真机行为待批次 2 |
| Bye 立即释放；断线 3s 内释放；仅 host 侧注入 | `RunHost`：`ClassifyMessage` 认出 Bye → 立刻 `config.input->ReleaseAll()`；Closed/接收错误 → 释放；`bytes_received` 连续 3s 不变 → 释放；`config.input` 为空则完全不触发（client 不走 RunHost） | MSVC `/W4 /WX` 编译通过；时序验证待批次 2 |
| client 自检 / 回放 / 失焦路径 | `--input-selftest` 发 x/y ∈ {0, 5000, 10000} 的 9 组绝对 MouseMove 并打印回声；`--input-script` 逐行解码重编码发送并打印回声；`--on-focus-lost` 发一条 ReleaseAll 消息 | GCC + MSVC 编译通过；端到端待批次 2 |
| 100 条回放夹具字段与 wire 名一致 | `input_replay.ndjson`，每行由 `EncodeInput` 同序字段构成 | 独立校验程序：`lines=100 failures=0` |

## 3. 命令与原始输出

### 3.1 GCC 单测

```powershell
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror `
  -I d:\MyProg\NYCDesk\native\common\include -I d:\MyProg\NYCDesk\tests\native `
  tests\native\input_pipeline_test.cpp tests\native\keymap_test.cpp `
  native\common\src\input\input_pipeline.cpp native\common\src\input\keymap.cpp `
  tests\native\run_tests.cpp -o $env:TEMP\nycdesk-input\input_tests.exe
```

```text
=== run --filter=input_pipeline ===
[ RUN      ] input_pipeline_contract_scancodes
[       OK ] input_pipeline_contract_scancodes
[ RUN      ] input_pipeline_rejects_high_byte_extended
[       OK ] input_pipeline_rejects_high_byte_extended
[ RUN      ] input_pipeline_drops_stale_sequences
[       OK ] input_pipeline_drops_stale_sequences
[ RUN      ] input_pipeline_merges_moves_within_tick
[       OK ] input_pipeline_merges_moves_within_tick
[ RUN      ] input_pipeline_merges_relative_moves
[       OK ] input_pipeline_merges_relative_moves
[ RUN      ] input_pipeline_buttons_never_merge
[       OK ] input_pipeline_buttons_never_merge
[ RUN      ] input_pipeline_flushes_move_before_button
[       OK ] input_pipeline_flushes_move_before_button
[ RUN      ] input_pipeline_rejects_unknown_kind
[       OK ] input_pipeline_rejects_unknown_kind
[ RUN      ] input_pipeline_rejects_none_button
[       OK ] input_pipeline_rejects_none_button
[ RUN      ] input_pipeline_decodes_modifier_bits
[       OK ] input_pipeline_decodes_modifier_bits
[ RUN      ] input_pipeline_handles_release_all_message
[       OK ] input_pipeline_handles_release_all_message
[ RUN      ] input_pipeline_release_all_resets_sequence_window
[       OK ] input_pipeline_release_all_resets_sequence_window
[ RUN      ] input_pipeline_focus_lost_keeps_sequence_window
[       OK ] input_pipeline_focus_lost_keeps_sequence_window
[ RUN      ] input_pipeline_wheel_passthrough
[       OK ] input_pipeline_wheel_passthrough

用例 14 个，失败 0 个，断言失败 0 处

=== run --filter=keymap ===
[ RUN      ] keymap_contract_examples
[       OK ] keymap_contract_examples
[ RUN      ] keymap_rejects_illegal_layouts
[       OK ] keymap_rejects_illegal_layouts
[ RUN      ] keymap_maps_letters_and_digits
[       OK ] keymap_maps_letters_and_digits
[ RUN      ] keymap_maps_navigation_and_function_keys
[       OK ] keymap_maps_navigation_and_function_keys
[ RUN      ] keymap_maps_modifiers_and_editing_keys
[       OK ] keymap_maps_modifiers_and_editing_keys
[ RUN      ] keymap_maps_numpad
[       OK ] keymap_maps_numpad
[ RUN      ] keymap_unknown_vk_does_not_touch_out
[       OK ] keymap_unknown_vk_does_not_touch_out

用例 7 个，失败 0 个，断言失败 0 处
```

### 3.2 MSVC `/W4 /WX` 单 TU 编译

```powershell
$MSVC='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207'
$SDK='C:\Program Files (x86)\Windows Kits\10'; $VER='10.0.26100.0'
$env:INCLUDE="$MSVC\include;$SDK\Include\$VER\ucrt;$SDK\Include\$VER\shared;$SDK\Include\$VER\um;$SDK\Include\$VER\winrt;$SDK\Include\$VER\cppwinrt"
$env:LIB="$MSVC\lib\x64;$SDK\Lib\$VER\ucrt\x64;$SDK\Lib\$VER\um\x64"
$env:PATH="$MSVC\bin\Hostx64\x64;$env:PATH"
cl /nologo /c /std:c++17 /W4 /WX /permissive- /utf-8 /EHsc `
  /I d:\MyProg\NYCDesk\native\common\include /I d:\MyProg\NYCDesk\native\win_media `
  <file> /Fo"$env:TEMP\nycdesk-input\<name>.obj"
```

```text
input_win.cpp
host_runner.cpp
input_pipeline.cpp
keymap.cpp
main.cpp
```

（5 个 TU 全部 exit=0，无 warning。）

### 3.3 夹具校验

```text
lines=100 failures=0
```

校验程序逐行 `DecodeInput`，并对所有 `Key` 再跑 `IsValidScanCode`。

## 4. `protocol::Input` 实际定义（读到的原文）

```cpp
enum class InputKind : std::uint8_t {
  MouseMove = 0,
  MouseButton = 1,
  MouseWheel = 2,
  Key = 3,
  ReleaseAll = 4,
};

enum class MouseButton : std::uint8_t {
  None = 0,
  Left = 1,
  Right = 2,
  Middle = 3,
  X1 = 4,
  X2 = 5,
};

struct Input {
  InputKind kind{};  // required
  std::uint32_t seq{};  // required
  std::int32_t x{};
  std::int32_t y{};
  std::int32_t dx{};
  std::int32_t dy{};
  MouseButton button{};
  bool down{};
  std::int16_t wheel{};
  std::uint16_t scan_code{};
  std::uint16_t modifiers{};
  std::uint32_t display_id{};
  static constexpr MsgID kMessageId = MsgID::Input;
};
```

wire JSON 字段（`EncodeInput`）：`kind, seq, x, y, dx, dy, button, down, wheel, scan_code, modifiers, display_id`。
业务 JSON 是**裸对象**，没有消息 ID 包装（`DecodeByeEx` 字段全可选，不能用来判别类型）。

## 5. P1 采用的补充口径（schema 未冻结，批次 2 需对齐）

1. **`x/y` 归一化**：0..`kAbsoluteNormScale`(10000) 线性映射到 [0,1]；`dx/dy` 任一非 0 视为相对移动，否则绝对移动。
   本任务书要求 selftest 发 0/0.5/1，但 wire 没有比例字段，必须约定一个满量程。**批次 2 要与 Dart/Android 对齐后写进 contracts.md。**
2. **`modifiers` 位序**：bit0 Ctrl / bit1 Alt / bit2 Shift / bit3 Meta（按 schema 字段注释顺序推断；schema 没给数值）。
3. **seq 策略**：TCP 有序流上要求严格单调；`seq <= seq_max` 一律丢弃（回退与重复都计入 `dropped_stale`），
   256 条位图用于有界地记录最近已见 seq、区分「重复/丢旧」。若后续允许 UDP/乱序，需要改为窗口内乱序接收。
4. **小键盘回车**：Win32 没有独立 VK（`VK_RETURN` + 原始事件 E0 位）。`TryVkToScanCode` 返回主回车 `0x001C`，
   小键盘回车必须走新增的 `TryVkToScanCodeEx(vk, true, out)` → `0x011C`；仅 `--legacy-vk` 路径需要。

## 6. 缺口与未验证项

- **host CLI 未创建真实 `InputBackend`**：`HostConfig::input` 已预留并由 `RunHost` 使用，但 `native/host/main.cpp`
  本任务不允许改（除 `--echo-input`），P1 媒体引擎也没接进 host。因此 Bye/Closed/3s 三条释放路径目前只有编译保证，
  实际注入释放要在批次 2 接入媒体引擎后验证。
- **client 无窗口**：`--on-focus-lost` 是手工触发路径（发一条 ReleaseAll 消息），不是真实失焦事件；
  P1 CLI 没有窗口/焦点概念，报告如实说明。
- **`--input-selftest` 的 ok:true 依赖宿主 `--echo-input`**：没有回声时打印 `ok:false` + 发送统计并给出 stderr 提示；
  端到端命令形如 `nycdesk_host --echo-input` + `nycdesk_client --port <N> --input-selftest`，本批次未执行（共享构建目录被禁）。
- **`ReleaseAll` 的同键歧义**：用户物理按住、同时远端也注入过同一个键时，`GetAsyncKeyState` 只能看到聚合状态，
  释放会把用户那一路也清掉；这是 Win32 无法区分的固有限制（原实现同样存在，本次只保证不碰「我们从没按过的键」）。
- **`InputPipeline` 尚未接进 host 主循环**：`RunHost` 现在仍直接 `DecodeInput` 后回声/丢弃，未调用 pipeline；
  按任务书单测层完成，接线属批次 2。
- **CMake 未注册**：`input_pipeline.cpp`/`keymap.cpp` 需由主控加入 `common_sources`，两个测试文件加入测试目标。
- **未跑真机**：客户端→宿主注入、Shift+字母、方向键、小键盘回车的实际落点全部待批次 2；本批次只保证单测、逐 TU 编译、
  夹具可解码。
