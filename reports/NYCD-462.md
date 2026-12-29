# NYCD-462 · Windows 桌面主控端补「隐私屏」开关 + 同族远程控制功能评估

## Outcome

**已完成**：Windows 桌面主控端（Flutter）现在有「隐私屏」开关，走 native FFI v1.32 + Dart 控制器/UI，
真宿主 + 真 DLL + 真遮罩窗口行为验证通过；同族远程控制功能（`lock_screen` / `unlock` /
`unlock_service`）的评估写在本文末尾，**只写报告、未实现**。

- 协议与宿主侧早就有 `privacy_screen` / `privacy_screen_ack`（schema_rev 12），Android 主控端也有
  入口；缺的是**桌面主控端**这一跳：FFI 没有导出/事件、`client_runner` 没有 ack 回调、Dart 没有
  控制器和界面。本次补的就是这一跳，协议 schema 与 `native/win_media` 一行未动。
- 语义与 Android `RemoteControlState` 的隐私屏那一半逐条对齐：请求发出后**不做乐观置位**，等
  `privacy_screen_ack` 才变；降级（`enabled=1, capture_excluded=0`，遮罩在但没从捕获排除 → 远端
  也会黑）单独一态；失败保持远端实际状态并给出原因；3s 超时复位 busy，允许再点。
- 入口遵循 D-03「一个能力一个入口」：工具条按钮 `sessionToolbarPrivacy`（开=绿、降级=黄、不可用=灰）
  + 面板「远程控制」区的状态读数（`controlPanelRemoteControl` / `controlPanelPrivacyStatus` /
  `controlPanelPrivacyMessage`），与声音/静音同模式。

### 根因（为什么以前没有）

- `protocol/schema/protocol.toml:1122-1148` 在 schema_rev 12 就定义了 `session.privacy_screen`(17) /
  `session.privacy_screen_ack`(18)；`native/win_media/session_control_win.cpp:437-490` 的
  `SetPrivacyScreen` 与 `native/common/src/session/host_runner.cpp:2003` 的
  `privacy_screen requested ...` 日志早已存在；Android `RemoteControlState.kt` 也早已消费。
- 桌面主控端的 `native/ffi/nycdesk_ffi.h` 没有 `nycdesk_privacy_screen_*` 导出；`peer_session.cpp`
  的 `HandleJson` 把 `privacy_screen_ack` 归在「只计数、不回调」的 ack 分支里；`client_runner.cpp`
  没有发送泵与 ack 回调；Dart 侧没有 `PrivacyScreenChannel` / 控制器 / 界面。所以不是协议或宿主
  缺陷，是桌面端入口缺失。

### 实现（file:line）

**Native（common + FFI）**

- `native/common/include/nycdesk/session/session_control.hpp:336`：新增 `PrivacyScreenClient`
  （`Request` / `TakePending` / `MarkPending` / `OnAck` / `FailUnsupported` / `HasAwaitingReply` /
  `snapshot`）；`native/common/src/session/session_control.cpp:159-245` 实现。只接受与在途请求同
  `seq` 的 ack；失败保持原 `enabled` / `capture_excluded`；`MarkPending` 清 `awaiting_reply_`，
  避免一条无关的 `VERSION_UNSUPPORTED` 被记到没发出去的请求上。
- `native/common/include/nycdesk/session/peer_session.hpp:244,611`：新增
  `PrivacyScreenAckHandler` / `SetPrivacyScreenAckHandler`；`native/common/src/session/peer_session.cpp:1943`
  把 `IsPrivacyScreenAckJson` 从「只计数」分支拆出，单独解码并回调（其余 lock/unlock ack 仍只计数）。
- `native/common/include/nycdesk/session/client_runner.hpp:523-526`：`ClientConfig` 新增
  `privacy_screen_control` / `on_privacy_screen_ack`；`native/common/src/session/client_runner.cpp:370-380`
  把老被控端回的 `VERSION_UNSUPPORTED` / `CAPABILITY_UNSUPPORTED` 翻成隐私屏失败结论（只在确实
  有请求在等回包时翻，不抢别的能力的错）；`:703-716` 打印
  `privacy_screen_ack seq=... ok=... enabled=... capture_excluded=... error_code=...` 并回调；
  `:1485-1496` 主循环泵 `privacy_screen_sent seq=... enabled=...`。
- `native/ffi/nycdesk_ffi.h:926-955`：`NYCDESK_EVENT_PRIVACY_SCREEN_STATE 17`、
  `NYCDESK_PRIVACY_ERR_NONE/UNSUPPORTED/FAILED`、`NycdeskPrivacyScreenStatus`（`struct_size` 前缀
  写入，`seq` / `pending` 是尾部追加字段）、4 个导出
  `nycdesk_privacy_screen_available/set/status/message`；版本 minor 32、ABI `0x00010020`、导出数 106。
- `native/ffi/nycdesk_ffi.cpp:887-908`：ack 回调把 `PrivacyScreenClient` 快照写进 State 并发
  `NYCDESK_EVENT_PRIVACY_SCREEN_STATE`（payload 12 字节：`ok` / `enabled` / `capture_excluded`）；
  `:3148-3232` 四个导出实现（`status` 按 `struct_size` 前缀写；无会话时 `available=0`、`set` 返回
  `NYCDESK_ERR_UNSUPPORTED`）。
- `native/win_media/tests/ffi_smoke_test.cpp`：ABI 断言改 `0x00010020`、版本 `1.32.0`、v1.32 注释；
  `native/ffi/tests/ffi_linux_smoke.cpp`：版本串从旧的 `1.28.0` 改为 `1.32.0`。

**Dart（FFI 绑定 + 控制器 + UI）**

- `apps/desktop_ui/lib/native/ffi.dart`：事件 17、隐私屏错误常量、`NycdeskPrivacyScreenStatus` struct、
  `PrivacyScreenStatusSnapshot`、typedef、字段、单独 try 绑定（缺符号只影响隐私屏）、
  `supportsPrivacyScreen` / `privacyScreenAvailable/Set/Status/Message`。
- `apps/desktop_ui/lib/native/desktop_native.dart:457-466,510,757-775,864`：`PrivacyScreenChannel`
  抽象、`PrivacyScreenStateEvent`、`FfiDesktopNative` 实现、`_onNativeEvent` 处理事件 17、dispose 关闭流。
- `apps/desktop_ui/lib/src/session/privacy_screen_controller.dart:22`：`PrivacyScreenController`
  （留存快照先读再订阅、3s 超时、busy 防连点、降级/失败/留存快照、`actionLabel` / `statusText`）与
  `privacyScreenErrorText`。
- `apps/desktop_ui/lib/src/session/control_panel.dart:868-900`：新增「远程控制」区与隐私屏状态读数；
  `apps/desktop_ui/lib/src/session/session_shell_page.dart:308-310,856`：控制器与工具条按钮
  `sessionToolbarPrivacy`（开=绿、降级=黄、不可用=灰）。
- 透传链：`apps/desktop_ui/lib/main.dart`、`lib/src/shell/app_shell.dart`、
  `lib/src/pairing/pairing_page.dart`、`lib/src/platform/platform_gateway.dart` 均加
  `privacyScreenChannel`。

**测试与文档**

- `tests/native/session_control_test.cpp`：6 条 `privacy_client_*` 用例（不乐观置位/降级/失败保持/
  迟到 ack 忽略/unsupported 失败/挂起重试新 seq）。
- `tests/native/peer_session_test.cpp`：`peer_session_privacy_screen_client_round_trip_reports_effective_state`。
- `tests/native/ffi_lifecycle_test.cpp`：`status` 的 `struct_size` 前缀/过小拒绝 + 无会话
  `available=0` / `set` 返回 `UNSUPPORTED`。
- `apps/desktop_ui/test/privacy_screen_test.dart`：6 条控制器单测 + 5 条 widget 测试；
  `test/support/privacy_fakes.dart`：`FakePrivacyScreenChannel`（只提供 `emitState`，不模拟状态机）。
- `docs/desktop-ffi-v1.md`：minor 32、ABI `0x00010020`、事件 17、新增 §3.14、§9 表加 §3.14、导出数
  102→106；`docs/contracts.md`：ABI/导出数/v1.32 说明。

### 行为验证（真宿主 + 真 DLL + 真遮罩窗口）

隔离宿主（`--profile test` + 独立 `--instance-dir` / `--identity-dir` + `--echo-only` +
`--require-code-file` 临时文件，脚本结束即删）→ `nycdesk_connect_persistent_tls` 建会话 →
`nycdesk_privacy_screen_set(1)` → 等 ack → 查遮罩窗口 → `set(0)` → 查隐藏。临时脚本
`D:/tmp/nyprivacy/run_privacy_e2e.py` 已随收口删除。

- 宿主日志（`privacy_screen requested ...`）：
  - `privacy_screen requested enabled=1 ok=1 applied=1 capture_excluded=1 outcome=applied err=0`
  - `privacy_screen requested enabled=0 ok=1 applied=0 capture_excluded=0 outcome=applied err=0`
- 客户端日志（`privacy_screen_sent` / `privacy_screen_ack`）：
  - `privacy_screen_sent seq=1 enabled=1`
  - `privacy_screen_ack seq=1 ok=1 enabled=1 capture_excluded=1 error_code=`
  - `privacy_screen_sent seq=2 enabled=0`
  - `privacy_screen_ack seq=2 ok=1 enabled=0 capture_excluded=0 error_code=`
- FFI 快照：开 `have_state=1 ok=1 enabled=1 capture_excluded=1 error_code=0 seq=1 pending=0`；
  关 `have_state=1 ok=1 enabled=0 capture_excluded=0 error_code=0 seq=2 pending=0`。
- 遮罩窗口：`hwnd=1182584 visible=True ex_style=0x80000a8`（`WS_EX_TOPMOST` + `WS_EX_TRANSPARENT`
  + `WS_EX_NOACTIVATE` + `WS_EX_TOOLWINDOW`）、`fg_is_overlay=False`、
  `GetWindowDisplayAffinity=0x11`（`WDA_EXCLUDEFROMCAPTURE`）、`rect=(0,0,1920,1080)` 覆盖
  `virtual=1920x1080`；`set(0)` 后 `visible=False`。
- `build/win_media/session_control_win_test.exe`：`overlay_content_mean_luma=0.01`，
  `session_control_win: 全部断言通过`（遮罩确实是黑的，且属性断言通过）。
- 说明：没有在真实桌面上自动点 UI 按钮（仓库硬规则禁止向用户真实桌面注入输入）；「按钮 → 控制器 →
  通道」由 widget 测试覆盖，「FFI → 宿主 → 遮罩」由上面的真进程测试覆盖，两段合起来是完整链路。

### 测试与门禁数字（本 worktree 实测）

- **MinGW**：`cmake --build --preset common-mingw-debug` 成功；`ctest --test-dir build/ci/common-mingw-debug
  --output-on-failure` → **116/116 passed**（380.93s）；聚焦用例：`--filter=privacy_client` **6/6**、
  `--filter=peer_session_privacy` **2/2**、`--filter=session_control` **11/11**。
- **MSVC**：`bash tools/build/build_win_media.sh` → 0 告警，产出 `build/win_media/nycdesk_ffi.dll` 等；
  `ctest --test-dir build/win_media --output-on-failure` → **46/46 passed**（1 个 `session_control_win`
  被 ctest 标 Skipped，手动运行 `build/win_media/session_control_win_test.exe` 通过，见上）；
  `ffi_smoke_test.exe` PASS、`ffi_lifecycle_test.exe` PASS。
- **Flutter**：`flutter analyze` → **No issues found!**；`flutter test -j 1` → **1276 passed / 4 skipped**
  （203.9s，串行）；`flutter build windows --debug` → 成功
  （`apps/desktop_ui/build/windows/x64/runner/Debug/nycdesk_desktop_ui.exe`）。
- **门禁**：`python tools/ci/runall.py` → **12/12 PASS**；`--selftest` → **82/82 DETECTED -> OK**；
  `python protocol/codegen/gen.py --check` → **95 file(s) up to date**（schema_rev=37, messages=83,
  errors=53）；`python tools/ci/docs_drift.py` → **0 drift(s)**；`python -m ruff check tools/ci` →
  **All checks passed!**。
  - dup：`31139/2092378`（1.49%），`cap=31386`，**headroom=247**，`blocks=10`，
    `input_digest=f28e0de2e294`；已按流程 `--update-baseline` 并重签 `rules.lock.json`
    （6 files / 116 keys / 0 changed）。
  - boundary：`native/win_media` **16742（未动）**、`native/linux_media` 8315、
    `apps/android/app/src/main` 18464；violations=0。
  - common_sync：common=101 / win=102 / excluded=4 / missing=0 / stale=0。
  - contract：31 checks / 94 files / schema_rev=37；semantic：44 pairs / 0 drifts；scancode：102；
    secret：1601 files / 0 leaks；trustpin：873 files / 0 violations；authgate：1707 files /
    49 declarations / 49 allowlisted；metrics：reuse=0.7422 / platform_loc=43521；
    rules_guard：6 files / 116 keys / 0 changed；docs_drift：17 files / 0 drifts。

### 边界

- 未改 `native/win_media`（余量 8 行原样保留）；未改 `protocol/schema/*.toml`（`privacy_screen` 协议
  早已存在）；未改生成物。
- 未更新 `DOC/STATUS.md`（留给 Captain 批量收口；`docs_drift` 不校验 FFI 版本）。
- 未跑 Android / Linux 车道（本次只改 Windows 桌面主控端与 common/FFI；common 改动由 MinGW/MSVC
  覆盖，Linux 车道留给 CI）。
- 临时目录 `D:/tmp/nyprivacy/` 收口已清；测试宿主/客户端进程已停。

## 同族远程控制功能评估（只写报告，未实现）

评估范围：`lock_screen`（锁屏）、`unlock`（远程解锁，口令注入）、`unlock_service`（远程解锁服务
开关/状态）。三者与隐私屏同属 `session.*` 会话控制族，协议与宿主侧都已存在，Android 主控端也已有
入口；桌面主控端目前**都没有** FFI 导出/事件、`client_runner` 发送与回调、Dart 控制器/UI。

### 现状盘点

| 层 | `lock_screen` | `unlock` | `unlock_service` |
|---|---|---|---|
| 协议（schema） | `lock_screen`(15) / `lock_screen_ack`(16)；`lock_state`(19) 推送；`lock_share_state`(58) 推送（schema_rev 12/13/32） | `unlock`(20) / `unlock_ack`(21)（schema_rev 14）；`password` 是整条协议唯一秘密字段 | `unlock_service_get`(22) / `unlock_service_set`(23) / `unlock_service_state`(24)（schema_rev 14） |
| 宿主（Windows） | `host_runner.cpp:1954` `SetLockScreenHandler` → `session_control_win.cpp:425` `LockWorkStation`；锁屏后 `lock_screen share=on` 共享安全桌面（`host_runner.cpp:1230-1311`）；`lock_state` 推送（`:2192`）；`lock_share_state` 失败上报 | `host_runner.cpp` 用 `SetAsyncUnlockHandler`（异步，避免占住会话循环 9.6s 导致断线）；`session_control_win.cpp:590-650` 经命名管道 + HMAC 调 SYSTEM 助手；`TranslateUnlockResult` 白名单分类 | `host_runner.cpp:2108` `SetUnlockServiceHandler` → `session_control_win.cpp:521/535` `QueryUnlockService` / `SetUnlockServiceEnabled`（SCM 实查/启停） |
| Android 主控端 | `RemoteControlState.kt` 二次确认、单程 `lockRequested`、`peerLocked`、`lock_share_state` 提示；`MainActivitySession.kt:431` 入口 | `RemoteUnlockState.kt` 3 次上限、不自动重试、只在 `peerLocked==true` 时允许发口令、失败分类、`attempts` 时间窗口重置 | `RemoteUnlockState.kt` 的 `serviceRunning/serviceAvailable/serviceReason`；`MainActivitySession.kt:355-410` 查询/切换 |
| 桌面主控端 | **缺**：FFI 无导出/事件；`peer_session.cpp:1958` 只计数 `lock_screen_ack`，`:1976` 只计数 `lock_state`，`:1965` 忽略 `lock_share_state`；`client_runner` 无发送/回调；Dart 无控制器/UI | **缺**：FFI 无导出/事件；`peer_session.cpp:1958` 只计数 `unlock_ack`；`client_runner` 无发送/回调；Dart 无控制器/UI；`lock_state` 也未接入（无法判断是否锁屏） | **缺**：FFI 无导出/事件；`peer_session.cpp:1958` 只计数 `unlock_service_state`；`client_runner` 无发送/回调；Dart 设置页只有**本机** `UnlockServiceControl`（`apps/desktop_ui/lib/src/settings/unlock_service_control.dart`，走 `unlock_service` ctl 子进程），不是远程会话控制 |

### 逐项评估

| 功能 | 桌面端需要补什么 | 主要风险 / 约束 | 预估工作量 | 建议 |
|---|---|---|---|---|
| **`lock_screen`** | ① FFI：`nycdesk_lock_screen_available/set/status/message` + `NYCDESK_EVENT_LOCK_SCREEN_STATE` / `NYCDESK_EVENT_LOCK_STATE` + `NycdeskLockState` 快照（`locked` / `have_state` / `seq` / `lock_error` / `error_code` / `message`）；② `peer_session`：`LockScreenAckHandler` / `LockStateHandler` / `LockShareStateHandler` + `SendLockScreen`；③ `client_runner`：发送泵 + ack/推送回调 + 日志；④ Dart：控制器（二次确认、单程 `lockRequested`、`lock_state` 按「不重复 seq」去重、`lock_share_state` 失败原因）、工具条/面板入口；⑤ 测试与文档 | 锁屏是**单程动作**：锁上后输入失效、画面切到安全桌面，界面必须说清「不是断线」，且必须二次确认；不能自动重试；`lock_state` 的 `seq` 只在宿主实例内单调（宿主重启归零，按不重复去重，NYCD-322 教训）；`lock_share_state` 的失败原因（服务未装/忙/过旧/本地失败）必须送到界面，否则用户只看到黑屏会反复重连/锁屏；锁屏共享依赖 SYSTEM 助手，未安装时只能看到黑屏 | 约 1.5–2 人日（native FFI + client_runner + Dart 控制器/UI + 测试 + 文档；真机锁屏验证需用户空闲 >5 分钟窗口，另计） | **优先级最高**：与隐私屏同形（协议/宿主/Android 全齐，桌面端只差入口），风险可控；先做它，`PrivacyScreenClient`/`PrivacyScreenController` 的模式可直接复用 |
| **`unlock_service`** | ① FFI：`nycdesk_unlock_service_available/get/set/status/message` + `NYCDESK_EVENT_UNLOCK_SERVICE_STATE` + `NycdeskUnlockServiceStatus`（`installed` / `running` / `available` / `reason`）；② `peer_session`：`UnlockServiceStateHandler` + `SendUnlockServiceGet/Set`；③ `client_runner`：发送/回调 + 日志；④ Dart：控制器 + 会话页/设置页入口（必须与本机 `UnlockServiceControl` 区分文案，避免两个「远程解锁」开关混淆）；⑤ 测试与文档 | `set` 会启停被控端 **SYSTEM 服务**，属于高影响操作，需要确认与明确文案；`running` 与 `available` 必须分开（服务在跑但无交互会话时不可解锁）；`set` 失败时回包仍是 SCM 真值，界面不能乐观置位；可能因权限返回 `AccessDenied`；不要与设置页本地 ctl 混用同一状态 | 约 1–1.5 人日（协议/宿主/Android 已有；桌面端 FFI + 控制器 + UI + 测试；无需改 win_media） | **优先级第二**：比 `unlock` 简单，风险主要是误操作启停服务；可先做只读状态，再做开关 |
| **`unlock`** | ① FFI：`nycdesk_unlock_available/send/status/message` + `NYCDESK_EVENT_UNLOCK_STATE`（以及 `lock_state` 事件，用于判断是否锁屏）；口令参数需要专门设计安全边界（建议 `Uint8List` / 字节缓冲入参，原生侧拷贝后立即清零，不复制到日志/异常/持久化）；② `peer_session`：`UnlockAckHandler` / `LockStateHandler` + `SendUnlock`；③ `client_runner`：发送/回调 + 日志（**绝不打印口令**）；④ Dart：控制器（3 次上限、不自动重试、只在 `lock_state=Locked` 时允许发送、失败分类白名单、口令不落日志/不持久化、时间窗口重置）、解锁对话框 + 锁屏态提示；⑤ 测试与文档 | **风险最高**：`password` 是整条协议唯一秘密字段，Dart `String` 不可清零，FFI 边界必须专门设计；只在 `lock_state=Locked` 时允许发送（否则口令会打到用户当前桌面）；必须异步（宿主已异步，客户端发送/等待 ack 不能阻塞 UI）；错误分类必须白名单，不能把 `UNLOCK_WRONG_PASSWORD` 当网络错误重试；3 次上限防账户锁定；依赖 `unlock_service` 已安装/运行/有交互会话；锁屏共享失败时只能看到黑屏，需要 `lock_share_state` 提示；真机验证需用户空闲 >5 分钟 + 锁屏前置（手机在收帧、`auto_unlock` 状态符合意图、`LogonUI` 不在跑） | 约 2.5–3.5 人日（FFI 安全边界 + 控制器/UI + 测试 + 真机锁屏验证窗口；不含 unlock_service 安装器改动） | **优先级第三，单独设计评审**：先做 `lock_screen` + `unlock_service`，再做 `unlock`；`unlock` 依赖 `lock_state` / `lock_share_state`，建议与它们一起排期 |

### 评估结论

1. 三个功能的协议、宿主、Android 侧都已存在，桌面端缺的是同一类「FFI 导出 + `client_runner`
   发送/回调 + Dart 控制器/UI」；隐私屏这次补的 `PrivacyScreenClient` / `PrivacyScreenController`
   就是可复用的模板（`available` / `set` / `status` / `message` + 事件 + 不做乐观置位 + ack 为唯一真相）。
2. 建议下一批顺序：**`lock_screen` → `unlock_service` → `unlock`**。前两个风险可控、工作量小；
   `unlock` 涉及口令安全边界与账户锁定风险，必须单独评审并安排用户空闲窗口做真机锁屏验证。
3. 三个功能都建议沿用隐私屏的「工具条入口 + 面板读数」模式（D-03 一个能力一个入口），但
   `lock_screen` 需要二次确认，`unlock_service` 需要与设置页本机开关区分文案，`unlock` 需要独立
   解锁对话框与锁屏态门禁。

## PR

- **PR #239**：https://github.com/colinqd/NYCDesk/pull/239（base `integration`，分支
  `feat/nycd-462-desktop-privacy-screen`，代码提交 `ebdf4e421b299921b0e81d0d814fa7cd080c9390`；
  已合入 `origin/integration`（NYCD-461 死代码清理，合并提交
  `2a569426c8d0cd441576c6ce525b17f81521f9a3`）；本报告随后提交）。
- 改动：31 个文件（含 `reports/NYCD-462.md`、`reports/stage-b-metrics.md`、
  `tools/ci/dup_baseline.json` / `rules.lock.json` 按门禁要求刷新；具体行数以 PR 页为准）。
- 自动评审：组织额度耗尽未跑成（`insufficient_credits`，无 findings）。

## Needs

- 无阻塞项。可选后续：把同族评估里的 `lock_screen` / `unlock_service` 排进下一批；`unlock` 单独
  设计评审。

## Cost

- 本线程：约 2 小时（native FFI/控制器/测试、Dart 控制器/UI/测试、真宿主行为验证、门禁与全量测试）；
  token 以平台账单为准。

## Lesson

- **「协议/宿主/Android 都有」不等于「桌面主控端有」**：隐私屏的协议、宿主遮罩、Android 入口都在，
  但桌面端缺 FFI 导出、`client_runner` 回调和 Dart 入口，用户点不到。补功能前先按「协议 → 宿主 →
  FFI → 客户端 → UI」逐层确认缺口在哪一跳，避免重复实现已有能力。
- **ack 是唯一真相，降级必须单独一态**：隐私屏最贵的错法是「界面说开了，远端其实没黑」或反过来
  「遮罩在但没从捕获排除，远端也黑」被报成成功；`enabled` / `capture_excluded` 必须原样从 ack 传到
  界面，请求发出后不做乐观置位。
- **测试夹具不要复制粘贴**：新测试先找 `test/support/` 的现有夹具；这次 `privacy_screen_test.dart`
  初版与 `audio_controls_test.dart` / `logs_page_test.dart` 撞了 4 个 dup 块（headroom 一度 −339），
  抽了 `privacyKey` / `privacyText` 辅助并补了有意义的断言后回到 headroom 247。
