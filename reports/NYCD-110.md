# 批次 1-a：主控端右键/多屏/生命周期 + FFI 自锁（NYCD-110，2026-12-03）

分支 `fix/batch1a-ctrl-lifecycle-ffi`，基线 `b5dcf8fc`（main）。七条改动全部落在
`apps/desktop_ui/` 与 `native/ffi/`、`native/win_media/render_win.cpp`；`native/common/`、`tools/ci/` 未动。

## Outcome

七条全部落地，判据全绿（数字见「验证」）。每条都先写红、再改绿，红的方式记在「我怎么让它红过」一节。

### 1) 右键/中键按 `event.buttons` 分派

| 位置 | 内容 |
|---|---|
| `apps/desktop_ui/lib/src/session/session_shell_page.dart:1826` | 一张掩码↔协议键的表 `_mouseButtons`（左/右/中） |
| 同上 `:1838` | `_buttonFromMask`：按下时按掩码查协议值 |
| 同上 `:1864` | `_onDown` 不再硬编码 `desktopButtonLeft`；本层不转发的键（X1/X2）直接 return |
| 同上 `:1904` | `_onUp` 改成接收 `PointerEvent`：`buttons` 是**抬起之后仍按着**的键，所以「按下过但已不在掩码里」才是刚抬起的；`PointerCancel` 的 `buttons` 恒 0，于是取消会把按住的键全补 up |

顺带替掉了原来的 `_leftDown` 布尔：多键同时按下（左+右）各记一条，抬起按键配对。

### 2) `_live` 改 `copyWith`

`apps/desktop_ui/lib/src/pairing/ffi_pairing_gateway.dart:607`：`_resizeToFrame` 里整体替换
`SessionLiveState(...)` 改成 `_live.value.copyWith(...)`，保留屏表、选中屏、会话存活状态。

### 3) 生命周期事件接线（活值取代配对快照）

| 位置 | 内容 |
|---|---|
| `apps/desktop_ui/lib/native/desktop_native.dart:159` | `DesktopSessionEvent`（running + 失败文案） |
| 同上 `:230` | 抽象接口 `sessionEvents`，**带默认空流**：假后端/预览不用改，调用方退回快照 |
| 同上 `:359` | `_onNativeEvent` 认 `CONNECTED/DISCONNECTED/FAILED`；FAILED 文案取 `last_error` 快照（payload 指针不可读） |
| `apps/desktop_ui/lib/src/pairing/pairing_gateway.dart:227,230` | `SessionLiveState.sessionRunning / sessionError`（`bool?`：null = 没报过，退回摘要） |
| `ffi_pairing_gateway.dart:155` | 拨号成功后订阅 `native.sessionEvents`，并用 `sessionRunning` 补一次种子（broadcast 流没有监听者时丢事件） |
| 同上 `:544` | `_onSessionEvent` 写进 live 状态 |
| `session_shell_page.dart:229,232` | `_sessionRunning`/`_sessionError`：live 优先、摘要兜底 |
| 同上 `:766` | 状态条按 `_sessionRunning` 写「会话进行中 / 已结束」 |
| 同上 `:781` | FAILED 文案落到 `sessionFailureCard`（以前只进日志） |

副作用（刻意）：`_inputReady` 走 `_sessionRunning`，远端断开后输入整体禁用，可交互画面层不再挂载。

### 4) 纹理桥注销先置 `expired`

`apps/desktop_ui/windows/runner/native_texture_bridge.cpp:92`：`expired.store(true)` 从
「只有 `texture_registrar_ == nullptr` 那一支」提到函数最前面。注销是异步的（引擎在 raster 线程回调
`OnTextureUnregistered`），中间任何一帧都会走到 `ObtainDescriptor`。

### 5) 屏表读取上限夹到 `total`

`apps/desktop_ui/lib/native/ffi.dart:1199`：第二次 `bind` 会把**真实总数**写回 `*count`，契约允许它大于
capacity（两次调用之间屏表变了）。循环上界改成 `min(count.value, total)`。

### 6) `Present` 返回前判 `GetDeviceRemovedReason`

| 位置 | 内容 |
|---|---|
| `native/win_media/render_win.cpp:167` | `Present` 在 `IsOk(status)` 时先 `CheckDeviceHealth()` |
| 同上 `:331` | `CheckDeviceHealth`：非 S_OK → `kDeviceLost` + `StatusFromHr` |
| 同上 `:800` | `ClassifyDeviceRemovedReason`（纯函数，可 ctest） |
| `native/win_media/win_internal.hpp:503` | 声明（测试探针区，不属于冻结契约） |

只加判定，没碰同步机制（keyed mutex 依旧不存在，也没补 `SHARED_KEYEDMUTEX`）。

### 7) `SetError` 自锁

`native/ffi/nycdesk_ffi.cpp:204` 新增 `SetErrorLocked`（假定已持锁）；`:400`、`:697` 两处
「会话线程已在运行」分支改用 `SetErrorLocked`。原来它们在有 `state->mutex` 的临界区里调 `SetError`，
而 `SetError` 会再锁同一把非递归 `std::mutex`。

## 根因

**1) 右键永远变成左键 —— 为什么写成这样、为什么以前没发现。**
`_RemoteSurfaceInput` 的第一版只有「拖拽 + 点击」两种意图，左键是唯一需要区分的键；中键分支是后来
为「本地平移」加的，但加的时候只写了 `if (canPan && middle) { 平移; return; }`，**没有回头改下面的转发路径**。
`desktopButtonRight/Middle` 是从 schema 生成出来的常量，「能力存在」是事实，于是审查看的是常量表而不是调用点。
更关键的是：一次右键与一次左键在协议上**形状完全相同**（kind=1 + button + down），下游的注入计数、
被控端回执、点击落点全都不区分按钮 id —— 没有任何一条既有断言会因为「button 字段写死」而变红，
唯一的表现是远端菜单不出来（以及 Explorer 里右键 = 左键选中）。

**2) 重建纹理清掉选中屏 —— 为什么。** `SessionLiveState` 是**逐批长大**的：帧尺寸 → 光标内嵌 → 注入统计 →
帧率 → 屏表。`_resizeToFrame` 整体替换那一行写于它只有 4 个字段的年代，而屏表/选中屏（schema_rev 10）
是半年后加的，加的人只给 `copyWith` 加了参数，没回头看「有谁在 new 整个对象」。
以前没发现：v1.12 的多屏用例只覆盖了「拉屏表 + 选屏」两拍，没有一拍是「选完屏之后重建纹理」；
而这条路径只在远端**换分辨率**时走，手工验证时换分辨率的人手上不一定选着副屏。

**3) 生命周期事件没人消费 —— 为什么。** DLL 从 v1 就发 CONNECTED/DISCONNECTED/FAILED，但 Dart 侧当时唯一
要回答的问题是「这次握手成没成」，答案是配对流程里的一个布尔；`SessionSummary.sessionRunning` 就是那时
拍的一张快照。会话页的定位是「只读展示壳」，它读摘要 —— 于是**配对之后的会话状态没有主人**。
以前没发现：成功路径上它恒为 true；用户主动断开时整页直接销毁，看不到它错；只有「远端自己掉了」
（宿主被杀、网断）才暴露，而 UI 侧从来没有一条用例模拟过远端断开，假后端把 `running` 写死。

**4) 注销顺序 —— 为什么。** `expired` 的设计是「引擎注销完成时置位」，`OnTextureUnregistered` 就是那个
完成回调；`texture_registrar_ == nullptr` 那一支是防御性后加的，顺手在里面补了 `expired.store(true)`——
于是同一件事有两个落点，而**「发起方必须先置位」这条不变量从来没写下来**。崩的地方在 ANGLE/D3D 打开一张
已经跟随 DLL 释放的句柄，表现是驱动级异常，看起来不像我们自己的 bug，窗口又只有一帧。

**5) 屏表越界 —— 为什么。** 两段式调用（先问长度、再按长度取）本来是防越界的；循环上界后来从 `total`
改成了 `count.value`，动机是「读第二次调用写回来的更新值」—— 对**值**是对的，对**上界**是错的。
上面那行注释写的是「C 侧契约保证不会越界」，说的是 C 不会写超我们给的 capacity，不是「Dart 可以按一个
更大的数去读」。以前没发现：单屏主机上 `total == count.value` 恒成立；越界读在 arena 里通常只是读到相邻
字节的垃圾，进程不崩，于是没有人拿到过证据。

**6) TDR 后照样报 FRAME_READY —— 为什么。** `Present` 的失败处理是围绕**有返回值**的 D3D 调用建的
（`Map`、`CreateTexture2D` 都给 HRESULT）。而热路径上的 `UpdateSubresource / CopySubresourceRegion /
Draw / Flush` 全是 void：设备丢了以后它们静默无效，于是函数一路「成功」。`FrameFailure` 里早就有
`kDeviceLost`，看起来像处理过了 —— 实际只有 NV12 的 `Map` 失败能到达它，Windows 桌面常态走的 BGRA 拷贝
路径一次也不会到。以前没发现：TDR 不能按需制造，`grep GetDeviceRemovedReason` 全仓为空，说明没人问过。

**7) `SetError` 自锁 —— 为什么。** 「已经在跑」这个判断天然要持有 `state->mutex` 才能读 `state->session`，
写这段代码时发现要报错，就顺手调了现成的 `SetError` —— 它内部**自己再取一次锁**。`std::mutex` 不可重入，
而重入是 UB，编译器不会说话。以前没发现：两个分支只在「第二次拨号」时命中；MSVC 把 EDEADLK 抛成异常，
被外层 `catch(...)` 兜成 `-6`（界面显示"内部错误"，看起来像别的问题）；MinGW 会永久挂死，但 MinGW 那套
preset 只编 `native/common`，`nycdesk_ffi.cpp` 在那里根本不参与编译，Linux 侧也没有用例拨号两次。

## 我怎么让它红过（新规矩，逐条）

| 断言 | 红的方式 | 观察到的红 |
|---|---|---|
| 右键分派（`session_shell_page_test.dart:125`） | 把 `_onDown`/`_onUp` 的 button 改回 `desktopButtonLeft` | `Expected [(2,true),(2,false)] / Actual [(1,true),(1,false)]` |
| 中键分派（`:160`） | 同上 | `Expected (3,…) / Actual (1,…)` |
| 重建纹理保屏（`ffi_pairing_gateway_test.dart:674`） | `_resizeToFrame` 改回整体替换 `SessionLiveState(...)` | `Expected: <2> / Actual: <0>`（选中屏被清回主屏） |
| 事件兑现（`:714`） | 删掉 `native.sessionEvents.listen(...)` + 种子 | `Expected: false / Actual: <null>` |
| 状态条改写（`session_shell_page_test.dart:197`） | chip 改回 `session.sessionRunning` | `Found 1 widget with text "会话进行中"` |
| 输入不再放行（同上） | 只把 `_inputReady` 改回 `session.sessionRunning` | `Found 1 widget with key sessionVideoSurface`（可交互层又挂上了） |
| 失败文案（`:233`） | 删掉 failure card | `Found 0 widgets with key sessionFailureCard` |
| 事件 kind 数值（`desktop_native_library_test.dart:88`） | Dart 常量 `nycdeskEventDisconnected` 3→4 | `Expected: <3> / Actual: <4>` |
| 设备丢失判定（`render_win_test.cpp:461`） | `ClassifyDeviceRemovedReason` 恒返回 `kNone`（= 修之前的行为） | `FAIL line 479 … == kDeviceLost` ×4，`0% tests passed` |
| 重复拨号不自锁（`ffi_smoke_test.cpp:793`） | 两处改回持锁调 `SetError` | `dup_connect first=0 second=-6`，`FAIL line 835/838`（-6 = EDEADLK 被 `catch(...)` 兜住） |
| C 侧生命周期事件真的发（`ffi_smoke_test.cpp:717`） | 注释掉客户端线程里的 `EmitEvent(…CONNECTED…)` | `FAIL line 719: lifecycle.connected >= 1`，`lifecycle connected=0 disconnected=1 failed=0` |

**NOT-PROVABLE（两条，如实记）**

- **条目 4（注销先置 expired）没有行为级断言。** `native_texture_bridge.cpp` 属于 Flutter 的 windows runner，
  不在任何 ctest 目标里；能拿到的最强证据是「runner 真的编得过」（见验证里 `flutter build windows`，该工程
  `/WX` 级严格：第一版中文注释就被 C4819 打成 error）。竞态本身需要一个 TDR/卸载时序，用户态无法按需制造。
- **条目 5（屏表上限夹到 total）没有单元断言。** 需要一条「两次调用之间屏表变大」的真实 DLL 会话
  （`total=1`、第二次 `count=2`），现有夹具做不到，而越界读在 Dart 侧不可观察（读坏内存不抛）。
- **条目 6 的端到端（真 TDR → FRAME_FAILED reason=4）未验证**，只验了判定函数；制造 TDR 要 GPU 复位。

## 验证

| 项 | 命令 | 结果 |
|---|---|---|
| Flutter 静态检查 | `cd apps/desktop_ui && flutter analyze` | `No issues found!` |
| Flutter 测试 | `cd apps/desktop_ui && flutter test -j 1` | 555 通过 / 2 跳过，`All tests passed!`（串行，`-j 1`） |
| MSVC 构建 | `bash tools/build/build_win_media.sh` | `告警行数: 0`，`PASS：win_media 构建成功，零告警`（`/W4 /WX`） |
| MSVC ctest | `ctest --test-dir build/win_media --output-on-failure` | 27/27 通过（含新增 `ffi_smoke` 两条断言、`render_win` 判定） |
| MinGW ctest | `cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug && ctest --test-dir build/ci/common-mingw-debug` | 61/61 通过 |
| Windows runner 编译 | `cd apps/desktop_ui && flutter build windows --debug` | `√ Built build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe` |
| 门禁 | `python tools/ci/runall.py` | 9/9 PASS；dup `ratio=0.014122 cap=14922 headroom=874 files=661 tokens=14048/994790`，`input_digest=8675fa44cc4357bd9b1c705fb2f41c008d62bd6c87225bd587ae7dedb71ca38c` |
| 门禁自检 | `python tools/ci/runall.py --selftest` | `SELFTEST 38/38 DETECTED -> OK` |
| 协议生成物 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=22, messages=49, errors=31)` |

新增测试里 `dup` 余量没有下降（808 → 874；`reports/` 不在 dup 窗口里，写完这份报告再量，`files`/`total_tokens` 与写之前完全一致）：新用例全部复用既有夹具（`test/support/session_page.dart` 的
`pumpSessionShellPage`/`sessionSummaryForTests`、`ffi_pairing_gateway_test.dart` 的 `FakeDesktopNative`、
`native/win_media/tests` 的 `check.hpp`），没有复制 setup 段。

**一处自己撞上的坑（已修，值得记）**：`apps/desktop_ui/windows/runner/*.cpp` 那个工程**不带 `/utf-8`**，
中文注释直接 C4819 → 被当 error。那个目录的既有注释全是英文，就是这个原因 —— 跟它保持一致，不要往 runner
里写中文。

## PR

无。按 CREW 铁律 4：本地提交在 `fix/batch1a-ctrl-lifecycle-ffi`，不 push、不开 PR，等 Captain 决定合入时机。

## Needs

无。合并由 Captain 发话；合的时候注意 `native/win_media/CMakeLists.txt` 我给 `ffi_smoke_test` 加了 `ws2_32`
（1d 段自己起一个只听不 accept 的 socket 当「沉默对端」），另一条线程若也改了这个文件需要并一下。

## Cost

单线程一轮，无子代理。一个 MSVC 全量构建 + 一次增量重建 ≈ 1 分钟/次（全量首次约 35 s），
ctest 全量 94 s，Flutter 全量 78 s，门禁 18 s。

## Lesson

- **「形状一样」的东西最容易被写死。** 左/中/右键在协议上是同一个结构，所以「写死左键」这件事在任何
  计数型断言里都不可见 —— 现在有一条断言直接盯 `button` 字段。
- **`bool?` 是快照与活值之间的诚实接口。** 新增的 `sessionRunning` 用 null 表示「这条流没报过」，
  逼调用方显式选兜底，而不是把「没事件」当成「已断开」（那会让老 DLL 上界面直接锁死）。
- **「谁负责置位」不写下来就会有两处。** `expired` 的教训：同一个状态有两个写点，迟早有一个在错误的时机。
- **失败的 d3d 调用不一定有返回值。** 只要一个函数是 void，就必须另外问一次状态，否则「成功」是默认值。
- **重入 `std::mutex` 是 UB，不是编译错误。** 所以「持锁」与「不持锁」必须用两个函数名区分开，
  而不是靠调用方记得。
