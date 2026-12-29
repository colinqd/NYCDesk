# NYCD-463 · 隐私屏第一批 native+协议：禁用本地键鼠钩子 + 自定义画面 + schema_rev 38

## Outcome

**已完成**：隐私屏第一批 native + 协议 + FFI（schema_rev 38、被控端本地键鼠低级钩子、自定义隐私画面、审计字段、多显示器接口预留、FFI v1.33 / ABI `0x00010021`），MinGW / MSVC 构建与聚焦测试、真宿主 + 真 DLL 行为验证、Flutter analyze + 隐私屏测试、门禁 12/12 全绿。主控端 UI（Android + 桌面开关默认开、静音联动）按任务书留给下一线程。

- **根因**：隐私屏协议（schema_rev 12）与宿主遮罩早已存在，但只有「全屏黑窗」——不能禁用被控端本地键鼠（机主在屏幕前仍能操作），遮罩文案写死，多显示器选择与自定义画面都没有入口；FFI v1.32 只暴露了 `set(enabled)`，没有 `block_input` 与 `input_blocked` 实际状态。
- **协议（schema_rev 38）**：`session.privacy_screen` 增加可选 `block_input`（bool，缺省 false = 老行为）与 `monitors`（`list<u32>`，预留，当前恒为全部）；`session.privacy_screen_ack` 增加可选 `input_blocked`（bool，实际钩子状态）。`protocol/schema/protocol.toml:379-388,420,1145,1148,1169`；`errors.toml:46` / `profiles.toml:30` 同步 38；`protocol/codegen/emit_cpp.py:593` 补 list 数值标量解码（u32/f32/bool 等）；`tools/ci/rules.toml:345` `schema_rev_max = 38`。
- **Common 层**：
  - `native/common/include/nycdesk/session/input_block.hpp:29,35`：`IsInjectedInputFlags` / `ShouldSwallowLocalInput`（只吞非注入事件）。
  - `native/common/include/nycdesk/session/privacy_screen_content.hpp:35,48,61`：`PrivacyScreenContent`、内容优先级（图片 > 文本 > 默认）、图片失败回退默认、`FitPrivacyImageRect` 整数等比居中。
  - `native/common/include/nycdesk/session/session_control.hpp:46-53,232-237,310-378` + `src/session/session_control.cpp:66-112,163-174,177-247`：`SetPrivacyScreen(enabled, block_input, result)`、`SetPrivacyScreenContent`、`PrivacyScreenControl` 的 `input_blocked` 状态机与 `Shutdown()` 同时收遮罩+钩子、`PrivacyScreenClient` 请求/ack/失败/快照带 `block_input`/`input_blocked`。
  - `host_settings.hpp:31-38` + `src/host_settings.cpp:96-123,127-160,166-178`：`privacy_text` / `privacy_image` 读写；仅隐私字段也算 `kLoaded`；类型不符 `kUnreadable`；`ClearHostSettings` 只清 `pair_code`、保留隐私字段。
  - `src/session/host_runner.cpp:1995-2011,2150-2158`：ack 写 `input_blocked`；审计行 `privacy_screen requested ... block_input=%d input_blocked=%d`；`PrivacyRevertOnExit` 判 `active() || input_blocked()`，会话结束打 `privacy_screen session_end reverted=1 input_blocked=0`。
  - `src/session/client_runner.cpp:704-706,1491-1494`：sent/ack 日志带 `block_input` / `input_blocked`；`src/session/peer_session.cpp:1812`：无 handler 的 fallback ack 显式 `input_blocked=false`。
- **宿主壳**：`native/host/main.cpp:206-207,1061-1072` 新增 `--privacy-text` / `--privacy-image`（仅本次运行覆盖）；`:1352-1372` 统一加载一次设置文件（`kUnreadable` 无条件告警），设置文件为底、CLI 覆盖；`:1637-1641` 会话开始前 `SetPrivacyScreenContent` 并打 `privacy_screen content image=%d text=%d`；`:1856-1857,2096-2098` 保存配对码时保留设置文件里的隐私字段。
- **Windows 平台层**：
  - `native/win_media/input_block_win.hpp:31-37` + `input_block_win.cpp:65-110`：`WH_KEYBOARD_LL` + `WH_MOUSE_LL` 低级钩子（`LLKHF_INJECTED|LLKHF_LOWER_IL_INJECTED` / `LLMHF_INJECTED|LLMHF_LOWER_IL_INJECTED`），吞非注入、放行注入；`ModuleForProc` 用 `GetModuleHandleExW(FROM_ADDRESS)`；装/撤幂等。
  - `native/win_media/session_control_win.cpp:66-67,288-299,317,356-358,388-398`：钩子装在遮罩线程（已有 `GetMessageW` 循环），通过 `kMsgInstallInputBlock` / `kMsgUninstallInputBlock` 同步 `SendMessageW`；遮罩线程 `CoInitializeEx(APARTMENTTHREADED)` / `CoUninitialize`；线程退出与 `StopOverlayThread` 清 `input_blocked`。
  - `:90-112,114-123,126-197,199-230`：`DrawOverlayText`（多行测量+垂直居中）、`LogImageFailure`（stderr 一行 `privacy_screen image_fallback path=… hr=…`，只打一次）、`DrawPrivacyImage`（WIC 解码 → `GUID_WICPixelFormat32bppBGR` → `FitPrivacyImageRect` → `StretchDIBits` HALFTONE）；`PaintOverlay` 按图片 → 文本 → 默认文案，图片失败回退默认文案。
  - `:247-255`：`CoverVirtualDesktop(hwnd, const std::vector<uint32_t>& monitor_ids)` 预留接口，当前忽略列表恒覆盖虚拟桌面（注释「预留，未实现」）。
  - `:618-665`：`SetPrivacyScreen(enabled, block_input, result)` 按语义装/撤钩子并写 `out->input_blocked`；`enabled=false` 一律撤钩子；`SetPrivacyScreenContent` 存宽字符串并 `InvalidateRect`。
  - `native/win_media/CMakeLists.txt:951,1048`：`session_control_win_test` 与 `ffi_smoke_test` 源码移到 `tests/native/`（沿用「用例放 tests/native 不占平台 LOC 预算」的既有约定），并链接 `windowscodecs`、编入 `input_block_win.cpp`。
- **FFI v1.33 / ABI `0x00010021`**：
  - `native/ffi/nycdesk_ffi.h:30,91,949,962`：`VERSION_MINOR 33`、ABI `0x00010021`、`NycdeskPrivacyScreenStatus` 末尾 `input_blocked`、新增 `nycdesk_privacy_screen_set_ex(instance, enabled, block_input)`（保留老 `nycdesk_privacy_screen_set` 签名；老 DLL 有同名导出，不能靠符号缺失探测，同 v1.30 `_ex` 惯例）。
  - `native/ffi/nycdesk_ffi.cpp:66,271,725,896,3165-3222`：版本串 `1.33.0`；`privacy_input_blocked` 状态与 ack 回写；`set` 转调 `set_ex(...,0)`；`status` 按 `struct_size` 覆盖写 `input_blocked`。
  - `apps/desktop_ui/lib/native/ffi.dart:489,838,850,1042,1332,2101,2111,2143`：`inputBlocked` 字段与快照；`_privacyScreenSetEx` 单独 try lookup；`supportsPrivacyScreenInputBlock`；`privacyScreenSet(instance, {enabled, blockInput=false})` 优先 `_ex`，老 DLL 且 `blockInput=true` 返回 `nycdeskErrUnsupported`（不静默降级）。
- **测试**：
  - `tests/native/session_control_test.cpp:347,362,400,414,427,462`：注入过滤、block_input 状态机、钩子失败如实上报、销毁自动撤、客户端请求/ack、内容模式与 fit 矩形。
  - `tests/native/protocol_codec_test.cpp:1512`：rev38 字段往返、老形态缺键默认、缺省编码、未知键忽略。
  - `tests/native/host_settings_test.cpp:212,232,256,273`：隐私字段往返、仅隐私字段、类型不符、Clear 保留隐私。
  - `tests/native/ffi_lifecycle_test.cpp:91-121`：旧 `struct_size` 不写 `input_blocked`、完整布局写 0、无会话 `set_ex` 返回 `UNSUPPORTED`。
  - `tests/native/ffi_smoke_test.cpp:161,165`：ABI `0x00010021`、版本 `1.33.0`。
  - `tests/native/session_control_win_test.cpp:168,195,318-337,365-402,417`：真窗口钩子装/撤、自定义文本/红图/坏路径回退（`overlay_image_mean_luma=76.25`）；锁状态观察抽成 `CheckLockState`，本机判不出锁状态时只跳过锁状态块，不连带跳过隐私屏断言。
  - `tests/native/session_lock_monitor_test.cpp`：FakeLockBackend 签名同步。
- **文档**：`docs/desktop-ffi-v1.md:19-20,72,908-960,1125-1130`（minor 33、ABI、事件表注、§3.14 重写、导出 107）；`docs/contracts.md`（ABI/107 导出/schema_rev=38）；`docs/session-channels.md:184` 新增 §5.7；`docs/README.md`、`docs/file-manager.md`、`DOC/STATUS.md:33`、`protocol/codegen/README.md` 同步 schema_rev 38。

### 协议 / FFI 变更表

| 项 | 旧 | 新 |
|---|---|---|
| `schema_rev` | 37 | **38** |
| `session.privacy_screen.block_input` | 无 | 可选 `bool`，缺省 false（老行为） |
| `session.privacy_screen.monitors` | 无 | 可选 `list<u32>`（预留，当前恒为全部） |
| `session.privacy_screen_ack.input_blocked` | 无 | 可选 `bool`（实际钩子状态） |
| FFI 次版本 / ABI | 32 / `0x00010020` | **33 / `0x00010021`** |
| FFI 导出数 | 106 | **107**（新增 `nycdesk_privacy_screen_set_ex`） |
| `NycdeskPrivacyScreenStatus` | 到 `pending` | 末尾追加 `int32_t input_blocked`（`struct_size` 校验） |
| 事件 17 payload | 12 字节 | 不变（`input_blocked` 从快照取） |

### 行为验证（真宿主 + 真 DLL + 真遮罩窗口）

隔离宿主（`--profile test` + 独立 `--instance-dir` / `--identity-dir` / `--settings-file` / `--tls-identity` + `--echo-only` + `--require-code-file` 临时文件，脚本结束即删）→ `nycdesk_connect_persistent_tls` → `nycdesk_privacy_screen_set_ex`。临时脚本 `D:/tmp/nypriv1/run_privacy_e2e.py` 已随收口删除。

- **场景 A（默认内容 + block_input 状态机）**：
  - 宿主日志：`privacy_screen requested enabled=1 ok=1 applied=1 capture_excluded=1 outcome=applied err=0 block_input=1 input_blocked=1` → `... block_input=0 input_blocked=0` → `... block_input=1 input_blocked=1` → `enabled=0 ... block_input=1 input_blocked=0` → 断开后 `privacy_screen session_end reverted=1 input_blocked=0`。
  - 客户端日志：`privacy_screen_sent seq=1 enabled=1 block_input=1` / `privacy_screen_ack seq=1 ok=1 enabled=1 capture_excluded=1 input_blocked=1 error_code=`；`seq=2` `block_input=0 input_blocked=0`；`seq=4 enabled=0 block_input=1 input_blocked=0`；`seq=5` 断开前 `input_blocked=1`。
  - FFI 快照：`have_state=1 ok=1 enabled=1 capture_excluded=1 error_code=0 seq=1 pending=0 input_blocked=1`；`set_ex(1,0)` 后 `input_blocked=0`；`set_ex(0,1)` 后 `enabled=0 input_blocked=0`。
  - 遮罩窗口：`ex_style=0x80000a8`（`WS_EX_TOPMOST|TRANSPARENT|NOACTIVATE|TOOLWINDOW`）、`GetWindowDisplayAffinity=0x11`（`WDA_EXCLUDEFROMCAPTURE`）、`rect=(0,0,1920,1080)` 覆盖 `virtual=1920x1080`、`fg_is_overlay=False`；`set_ex(0,1)` 后隐藏。
- **场景 B（设置文件自定义文本）**：`host-settings.json` 仅 `privacy_text`（无 `pair_code`）→ 宿主 `privacy_screen content image=0 text=1`；遮罩可见、`overlay_text_luma=0.0`。
- **场景 C（CLI `--privacy-image` 覆盖设置文件文本）**：宿主 `privacy_screen content image=1 text=1`（图片优先）、无 `image_fallback` 日志、遮罩可见。
- **场景 D（坏图片路径回退）**：宿主 `privacy_screen content image=1 text=1` + `privacy_screen image_fallback path=D:\tmp\nypriv1\e2e\red.png.missing hr=0x80070002`，遮罩仍可见（回退默认文案）。
- **像素级绘制**：由进程内 `session_control_win_test.exe` 验证：`overlay_content_mean_luma=0.02`（默认黑）、`overlay_image_mean_luma=76.25`（16x9 纯红 PNG 等比铺满，理论 0.299×255=76.25）、文本与坏路径回退 `<= 8`；跨进程 `PrintWindow` 对 `WDA_EXCLUDEFROMCAPTURE` 窗口返回全黑，故宿主级 E2E 只验内容交接/无回退日志/窗口属性，像素断言留在进程内用例。
- **说明**：没有在真实桌面上自动按物理键鼠或调用 `SendInput`（仓库硬规则禁止向用户真实桌面注入输入）；「物理键鼠被吞 / 注入放行」由 `input_block_filter_swallows_physical_and_passes_injected` 单测 + 钩子装/撤状态机 + 宿主日志 `input_blocked=1` 覆盖，真实物理键鼠与 Ctrl+Alt+Del 逃生口留待用户窗口验证（见 Needs）。

### 测试与门禁数字（本 worktree 实测）

- **MinGW**：`cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug` 成功；聚焦用例：`protocol_codec` **35/35**、`host_settings` **14/14**、`session_control` **14/14**、`--filter=privacy` **22/22**、`--filter=input_block` **1/1**、`--filter=session_lock_monitor` **6/6**。
- **MSVC**：`bash tools/build/build_win_media.sh` → `/W4 /WX` **0 告警**；`ffi_smoke_test.exe` **PASS**（`abi=0x00010021 version=1.33.0`）、`ffi_lifecycle_test.exe` **PASS**；`session_control_win_test.exe` 隐私屏断言全部通过（`overlay_content_mean_luma=0.02`、`overlay_image_mean_luma=76.25`、`image_fallback ... hr=0x80070002`），锁状态块因本机 `SHQueryUserNotificationState=QUNS_BUSY`（全屏应用占着）按设计 SKIP（退出码 77，ctest 标 Skipped）。
- **Flutter**：`flutter analyze` → **No issues found!**；`flutter test -j 1 test/privacy_screen_test.dart` → **11 passed**。
- **协议**：`python protocol/codegen/gen.py --check` → **95 file(s) up to date (schema_rev=38, messages=83, errors=53)**。
- **门禁**：`python tools/ci/runall.py` → **12/12 PASS**；`--selftest` → **82/82 DETECTED -> OK**；`python -m ruff check tools/ci` → **All checks passed!**。
  - dup：`31139/2099232`（1.4834%），`cap=31488`，**headroom=349**，`blocks=10`，`input_digest=51373d18b82f15457ffad8eae361fa6e4d81844da7dfe14736bc3a20bf93915b`；已 `--update-baseline` 并重签 `rules.lock.json`（6 files / 116 keys / 0 changed）。
  - boundary：`native/win_media` **16336 / 16750（余 414）**（把 `session_control_win_test.cpp` 与 `ffi_smoke_test.cpp` 移到 `tests/native/` 后；未抬预算）、`native/linux_media` 8315、`apps/android/app/src/main` 18464；violations=0。
  - contract：31 checks / 94 files / schema_rev=38；semantic：44 pairs / 0 drifts；scancode：102；secret：1604 files / 0 leaks；trustpin：877 files / 0 violations；authgate：1711 files / 49 declarations / 49 allowlisted；metrics：reuse=0.7444 / platform_loc=43115；rules_guard：6 files / 116 keys / 0 changed；docs_drift：17 files / 0 drifts。

## PR

- **PR #241**：https://github.com/colinqd/NYCDesk/pull/241（base **`integration`**，分支 `feat/nycd-463-privacy-screen-native`，代码提交 `096472c17d23656f747e09430fa3039c642f9f20`；本报告回填 PR 号后追加一次提交）。
- 改动 49 个文件（含本报告、`reports/stage-b-metrics.md`、`tools/ci/dup_baseline.json`、`tools/ci/rules.lock.json`）。

## Needs

- **需要用户窗口验证（真机/真桌面）**：
  1. 开启隐私屏 + `block_input=true` 后，被控端**物理键盘/鼠标**确实无反应，同时主控端远程操作正常（`SendInput` 注入带 `INJECTED` 标志放行）；`enabled=false` 后立即恢复。
  2. Ctrl+Alt+Del（SAS）逃生口可用（低级钩子不跨安全桌面，天然逃生）。
  3. 触摸/笔转鼠标事件是否带 `INJECTED` 标志（文档已如实写「需真机验证」）。
- **下一线程（主控端 UI）**：Android + 桌面「禁用本地键鼠」开关（默认开启，用 `supportsPrivacyScreenInputBlock` 判断老 DLL）、静音联动（隐私屏开启自动静音被控端扬声器，可选开关）；本线程按任务书未做 UI 与静音联动。
- **未实现（按批准口径）**：多显示器选择只留协议字段与 `CoverVirtualDesktop(hwnd, monitor_ids)` 接口，当前恒覆盖整块虚拟桌面。
- 无阻塞项。

## Cost

- 本线程约 1.5 小时（协议/生成物、common 状态机与设置、宿主壳、Win32 钩子与 WIC 绘制、FFI/Dart 绑定、单测、MinGW/MSVC 构建、真宿主 E2E、门禁与报告）；token 以平台账单为准。

## Lesson

- **新增导出而不是改旧签名**：老 DLL 有同名导出，加参数没法用符号缺失探测能力，旧调用方会把垃圾当 `block_input` 传入；`_ex` 缺符号时绑定退回老 set，能力探测才可靠（同 v1.30 先例）。
- **「锁状态判不出来」不该连带跳过隐私屏断言**：`session_control_win_test` 原来在 `ObserveAmbientLock` 失败时直接 `return 77`，整份用例的隐私屏断言一条都没跑；把锁状态块抽成 `CheckLockState` 后，本机 `QUNS_BUSY` 时隐私屏断言照跑、只跳过锁状态块。
- **平台 LOC 预算的既有出口是 tests/native**：`native/win_media` 只剩 8 行余量时，把两个用例文件移到 `tests/native/`（CMake 注释早已写明「用例放 tests/native 不占平台 LOC 预算」）即可回到余量 414，不需要抬预算。
- **跨进程 `PrintWindow` 对 `WDA_EXCLUDEFROMCAPTURE` 窗口返回全黑**：像素级遮罩内容验证必须留在进程内用例（`overlay_image_mean_luma=76.25`），宿主级 E2E 验内容交接、无回退日志与窗口属性。
