# 平台层与主控端审查（NYCD-108）

- 审查基线：`c70b0637`（main），协议 `protocol_version=2 / schema_rev=22`
- 范围：`native/win_media/`、`native/linux_media/`、`native/ffi/`、`native/unlock_service/`、
  `native/client/`、`native/host/`、`native/peer/`、`apps/desktop_ui/`（Dart + runner）、
  `docs/desktop-ffi-v1.md`
- 性质：**只读审查 + 方案**。本文不含产品代码改动。
- 口径：每条结论都给了 `文件:行号` 与读到的原样代码；实测到的用「实测」标出，静态推断的用
  「静态」标出，没验证的写在 §6「未证实」。不写「建议加注释」这类条目。

---

## 0. 结论

平台层的手艺比它的名声好：FFI 的字符串所有权、`struct_size` 版本化、帧不进 Flutter 图像管线、
renderer 与 state 两把锁的先后顺序（回调一律在锁外触发）——这几处都是**做对了**的，我逐条查过
`render_win.cpp:138-168` 与 `nycdesk_ffi.cpp:1240-1330`，没有发现锁序反转。Dart 侧的 FFI 绑定
也是干净的：54 个导出绑了 51 个，类型宽度与 4 个结构体布局逐项核过，`verifyEcdsaP256` 的
`LookupError` 路径明确按"本机无法验签"失败而不是放行。

问题集中在**「接口说了一件事，实现做了另一件」**这条缝上，而且都落在最上层：

1. 视频区的指针处理把**所有按键都当成左键**（`session_shell_page.dart:1863-1870`）：
   `desktopButtonRight` / `desktopButtonMiddle` 定义了但全仓无人使用。右键菜单永远打不开，
   而那个左键会落在用户想右键的位置上。这是唯一一条"每个用户每次使用都会撞上"的功能错误。
2. `nycdesk_connect*` / `nycdesk_listen*` 在会话已在运行时走的是一条**自锁路径**
   （`nycdesk_ffi.cpp:389-391`、`:685-687`）。MSVC 下 `std::mutex` 会抛 `EDEADLK`，被
   `catch(...)` 兜成 `INTERNAL`（实测：`rc=-6`、`last_error="连接参数处理异常"`），而契约说这一格
   是 `ALREADY_RUNNING(-9)`；同一个源文件用 MinGW/g++ 编译则**永久挂死**（实测：8s 未返回）。
   Linux 那份 `.so` 就是后者。这两处是 `ffi_smoke_test.cpp` 唯一没覆盖到的错误分支。
3. FFI 明明发了 `CONNECTED / DISCONNECTED / FAILED`，**Dart 侧一条都没有订阅**
   （`nycdesk_ffi.cpp:640-660` 发，`desktop_native.dart:310-352` 只认 FRAME_READY / FRAME_FAILED /
   FILE_*）。于是远端会话断掉之后，会话页仍写「会话进行中」、输入继续往一个死会话里投。
4. 渲染热路径上**没有任何一处问过设备还在不在**：`PresentBgra` 的常态分支
   （`render_win.cpp:429-436`）不查 HRESULT，TDR 之后照样返回 Ok 并继续 `FRAME_READY`。
   全仓 `grep GetDeviceRemovedReason` 为空，也没有一条重建设备的路径。
5. 任务书里的「D3D11 共享纹理 + **keyed mutex**」这个前提**不成立**：
   `grep KeyedMutex|AcquireSync` 全仓零命中，`render_win.cpp:367` 只有
   `D3D11_RESOURCE_MISC_SHARED`，同步靠的是一句 `Flush()`（§2）。这不是笔误——它说明
   这条跨设备路径今天依赖的是驱动在同一适配器上的顺序提交，而不是任何契约。
6. 解锁服务以 `LocalSystem` 自启，而 `install-service.cmd:7` 把 binPath 指向**构建目录**
   （`%~dp0..\nycdesk_unlock_service.exe`）：一条本机可写路径上的 exe 被换成别的程序，
   下次开机就以 SYSTEM 执行（§3）。这是本次唯一的提权类问题。

这六条都不是"再补一个开关"能解决的，它们各自指向一个更小的修法（§7），因此第一批值得做。

---

## 1. FFI 契约与线程模型

### [P0] 会话在跑时再调 `connect*`/`listen*`：MSVC 下报出错误的错误码，MinGW/Linux 下永久挂死

- 证据：`native/ffi/nycdesk_ffi.cpp:388-393`（`StartClientSession`，第二个同类点在 `:684-689`）

```cpp
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->session.joinable() && !state->session_finished) {
      SetError(state, NYCDESK_ERR_ALREADY_RUNNING, "会话线程已在运行");
      return NYCDESK_ERR_ALREADY_RUNNING;
    }
  }
```

  而 `SetError` 自己第一件事就是锁同一把锁（`:198-202`）：

```cpp
void SetError(const std::shared_ptr<State>& state, int32_t code, const char* message) {
  {
    std::lock_guard<std::mutex> lock(state->mutex);
```

- 实测（对 `build/win_media/nycdesk_ffi.dll`，只读加载，未改任何文件）：

```
listen_auth rc=0
before: last_error_code=0 session_running=1
connect rc=-6  last_error_code=-6  last_error='连接参数处理异常'  session_running=1
```

  同一段模式在两种工具链下的行为（15 行独立探针，非产品代码）：

```
MinGW g++ 16 (winpthreads): outer locked → 8s 超时未打印（EXIT=124，死锁）
MSVC 19.44 (/std:c++17)   : outer locked → inner threw exception（EXITCODE=0）
```

- 根因：`std::mutex` 不是递归锁。MSVC 的实现会**主动检测**自锁并抛 `std::system_error(EDEADLK)`，
  于是异常一路穿到 `nycdesk_connect_persistent_tls` 的 `catch (...)`（`:1139-1141`），变成
  `INTERNAL` + "连接参数处理异常"。winpthreads / glibc 的普通互斥量没有这个检测，重入就是死等。
  **同一个源文件在两个平台上语义不同**，而 `ffi_platform.hpp` 这条"平台差异唯一入口"纪律覆盖不到
  标准库实现差异——这是本次找到的最典型的跨平台分歧。
  另外，同文件 `:1443-1445` 的注释已经写明了「不要在 mutex 内 EmitEvent，会自锁」，说明作者知道
  这个坑，只是 `SetError` 这两处漏了。
- 影响：
  - Windows（出货形态）：用户点「连接」时若已有一条会话在跑，看到的是「连接参数处理异常」。
    更具体地，`ffi_pairing_gateway.dart:283-292` 的**多 pin 轮换**循环在 `disconnect()` 之后
    **立刻**再调 `connectPersistentTls`；`disconnect` 只置标志不 join，worker 尚未走到
    `FinishSession` 时 `session_finished` 仍是 false，这一跳就落进上面那条路径。用户看到的是
    证书轮换期偶发「内部错误」，而不是"正在试下一条 pin"。
  - Linux（`libnycdesk_ffi.so`，g++ 构建）：同一个动作让 Flutter UI isolate **永久阻塞**。
    FFI 调用是同步的，整个窗口失去响应，只能杀进程。
- 修法：`SetError` 拆成「需要锁的」和「假定已持锁的」两份，或者把两处调用点改成先放锁再报错。
  最小改动是干掉这两处 `SetError`：失败码已由返回值表达，`EmitEvent(FAILED)` 也由外层 `Fail()`
  负责，这里只需要一行 `return NYCDESK_ERR_ALREADY_RUNNING`。顺手把 `State::mutex` 改成
  `std::recursive_mutex` **不是**修法——那会让所有同类误用变成静默成功。
- 工作量：S
- 验证：加一条 ctest（不需要真机网络）：`nycdesk_create` → `nycdesk_listen_auth(...,"1234",0)`
  起会话 → 再 `nycdesk_connect_persistent_tls` 必须**在 1s 内**返回 `-9`。现在是 `-6`（MSVC）
  或永不返回（MinGW）。`ffi_smoke_test.cpp` 已有实例生命周期用例，可以原地加。

### [P0] 会话生命周期事件无人消费：断了界面还说"会话进行中"，输入继续投给死会话

- 证据：原生侧照常发四个生命周期事件（`native/ffi/nycdesk_ffi.cpp:795-799`、`:639-660`），
  常量在 Dart 侧也定义了（`apps/desktop_ui/lib/native/ffi.dart:48-51`），但唯一的回调体只认三类：

```dart
// apps/desktop_ui/lib/native/desktop_native.dart:310
  void _onNativeEvent(Pointer<Void> ctx, int kind, Pointer<Uint8> payload, int len) {
    if (kind == nycdeskEventFrameReady) { ... }
    else if (kind == nycdeskEventFileIncoming || ...) { ... }
    else if (kind == nycdeskEventFrameFailed) { ... }
  }
```

  `grep -rn "nycdeskEventConnected\|nycdeskEventDisconnected\|nycdeskEventFailed" apps/desktop_ui/lib/`
  除常量定义外**零命中**。

- 根因：`sessionRunning` 被当成"连接状态"用了，而它被取成**配对时刻的快照**写进 `SessionSummary`
  （`apps/desktop_ui/lib/src/pairing/ffi_pairing_gateway.dart:207` → `pairing_gateway.dart:99`
  的 `final bool sessionRunning`），此后再无更新点。FFI 那边特意为 COL-77 加了
  `nycdesk_session_established` 来修"把线程在跑当已连接"，但**会话中途断掉**这一类今天仍然没有
  任何通路，因为断开是通过事件发的，而事件没人听。
- 影响（三条，都是用户直接撞上的）：
  1. 远端被控机休眠/关宿主/网络中断 → 画面冻结在最后一帧，界面元素
     `session_shell_page.dart:757` 继续显示「会话进行中」。
  2. `_inputReady`（`session_shell_page.dart:227-231`）同样基于这个快照，所以键盘/鼠标继续被
     转发进一个已经没有接收方的队列；用户敲字没有任何回显也没有任何报错。
  3. `FAILED` 事件里的错误文本（例如 `"服务器证书与配置的 pin 不匹配"`）永远到不了 UI——
     `_live.frameError` 只由 `_onFrameFailure` 写，那只看帧级失败。
- 修法：`_onNativeEvent` 增加 `disconnected` / `failed` 两个分支，把结果投进一个新的
  `Stream<DesktopSessionEvent>`；`ffi_pairing_gateway` 订阅它并把 `SessionSummary.sessionRunning`
  改成**活值**（把 `final bool sessionRunning` 换成 `ValueListenable<bool>` 或让
  `SessionLiveState` 增一个 `sessionAlive` 字段，与已有 `_live` 同一条路）。这样
  `session_shell_page` 的两处消费点不用改语义、自动变活。
  **不要**走"UI 定时轮询 `nycdesk_session_running`"——那是把一个已有推送的事件通道换成轮询，
  而且 1s 粒度仍会漏掉快速失败。
- 工作量：M
- 验证：widget 测试注入一条 `disconnected` 事件后，会话页必须（a）不再显示「会话进行中」、
  （b）`onInput` 不再被调用。现在两条都会红。端到端判据：`nycdesk_peer --both` 起会话后
  kill 宿主，客户端 UI 在 2s 内出现"会话已断开"。

### [P1] `state->input` 有一半读写不在锁内，任意线程调用时是 use-after-free

- 证据：`native/ffi/nycdesk_ffi.cpp:244-252`（`ReleaseInput` 完全不加锁）

```cpp
void ReleaseInput(State* state) noexcept {
  if (state->input == nullptr) { return; }
  state->input->Stop();
  state->input->ReleaseAll();
  delete state->input;
  state->input = nullptr;
}
```

  而 `nycdesk_input_capturing`（`:1582-1590`）在持锁状态下解引用同一个指针：

```cpp
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  if (instance->state->input == nullptr) { return 0; }
  return instance->state->input->capturing() ? 1 : 0;
```

  `nycdesk_input_enable(0)`（`:1451-1454`）与 `nycdesk_destroy`（`:886`）都在**锁外**调
  `ReleaseInput`。

- 根因：`input` 这一项从"只有 UI 线程碰"的假设出发写成了裸指针，但 `forward_relative` 引入的
  采集线程也用 `State*` 当 sink ctx，于是这套成员事实上已经跨线程了，却只给了一半保护。
  `docs/desktop-ffi-v1.md` §6 的表把 `input_enable` / `release_all` 标成「任意线程」，契约与实现
  不一致。
- 影响：只有在两个线程同时调 `input_enable(0)` 与 `input_capturing` 时才成立（今天的 UI 都在同一
  isolate，所以是**潜在**而非现发）。但它是崩溃级的，而且下一次谁把状态条轮询搬到 worker isolate
  就会立刻踩到。
- 修法：`ReleaseInput` 里把"摘指针"放进锁、把"Stop/delete"留在锁外（与 `nycdesk_input_release_all`
  已经在用的同一手法），并把 `input` 改成 `std::shared_ptr<LocalInputSource>` 让在途的 sink
  回调持有引用。后者顺带解决下一个条目。
- 工作量：S
- 验证：ctest 里两个线程循环 `input_enable(1)/(0)` 与 `input_capturing` 各 10k 次，在
  Application Verifier / ASan 下不得报 UAF（现在需要跑很久才撞得上，所以判据是"不再新增"，
  严格做法是把 `input` 换成 shared_ptr 后加一条静态断言）。

### [P1] `destroy` 在持 state 锁的情况下销毁 D3D 渲染器，并且在 UI isolate 上最多阻塞 16s

- 证据：`native/ffi/nycdesk_ffi.cpp:888-891`

```cpp
    ReleaseInput(state.get());
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      ReleaseTexture(state.get());
    }
```

  `ReleaseTexture` 会走 `DestroyRendererHandle` → `renderer->Shutdown()` → 释放
  `ID3D11Device` / `ID3D11DeviceContext`（`render_win.cpp:180-196`），全部在锁内。
  随后 `:896-911` 用 `session_done.wait_for(16s)` 等会话线程。

- 根因：`ReleaseTexture` 需要锁来保护 `renderer` 这个 `shared_ptr` 的读写，但真正需要锁的只有
  "把 shared_ptr 摘出来并置空"这一瞬间；D3D 对象的析构被顺手留在了锁里。这跟文件自己在
  `nycdesk_simulate_frame:1443-1445` 写下的纪律是矛盾的（"不要在 mutex 内做会反过来取锁的事"）。
- 影响：drop D3D 设备上下文在驱动里可能花几十到几百毫秒；这段时间会话线程的
  `OnRendererFrameReady` 与 UI 线程的 `frame_status` 全被挡住。叠加 16s 的 join 上限，
  用户点"退出"或"断开连接"时窗口无响应——`desktop_native.dart:634-643` 的 `dispose()` 是同步
  跑在 UI isolate 上的。
- 修法：`ReleaseTexture` 拆成「锁内摘句柄」+「锁外 Shutdown/析构」，写法与
  `nycdesk_frame_copy:990-1000` 取 `RendererHandle` 拷贝一致：锁内 `renderer = std::move(state->renderer)`，
  锁外让它自然析构。16s 的 join 上限保留（它防的是 `listen` 无客户端），但要把
  `wait_for` 的时长与 `disconnect` 的语义一起写进 §6 的表（现在表里只写"最多等 16s"，
  没写"这段时间调用线程被阻塞"）。
- 工作量：S
- 验证：加一条 ctest 断言 `nycdesk_destroy` 在 `texture_create` 之后、无会话时 < 50ms 返回
  （现在 D3D 析构在锁内，判据是"锁内时间"——用 `ffi_smoke_test` 里已有的探针记持锁时长，
  或直接在 `ReleaseTexture` 里加 test-only 的临界区计时钩子）。

### [P2] 两个线程同时 `connect` 会 `std::terminate`（`std::thread` move 到 joinable）

- 证据：`nycdesk_ffi.cpp:396-411` 与 `:650-654`

```cpp
    std::unique_lock<std::mutex> lock(state->mutex);
    if (state->session.joinable()) { lock.unlock(); state->session.join(); lock.lock(); }
    state->session_finished = false;
    ...
    std::lock_guard<std::mutex> lock(state->mutex);
    state->session = std::move(worker);      // 若另一个线程刚把 worker move 进来 → terminate
```

- 根因：`StartClientSession` 的"检查 → 置 `session_finished=false` → 起线程 → 赋值"跨了三次加锁，
  没有一个"正在启动"的中间态把并发调用者挡在外面。检查条件用的是 `session_finished`，而它在
  第一次加锁之后立刻被另一个线程改成 false，于是两个调用者都能通过检查。
- 影响：文档 §6 把 `connect*` 标成「任意」，所以这是契约允许的调用方式；实际触发需要两个线程
  同时连，UI 今天不会这么做。后果是 `std::terminate`（静默杀进程，不产生任何错误码）。
- 修法：`State` 加一个 `std::atomic<int> starting{0}` 或直接用 `std::future`/`std::atomic_flag`
  把"启动中"当成第三种状态；检查条件从 `!session_finished` 改成
  `session_starting || !session_finished`。
- 工作量：S
- 验证：ctest 两个线程各调 50 次 `connect_ex` 指向一个死端口，进程必须不 terminate（判据：
  退出码为 0 且每个调用都有明确的返回值）。

### [P2] ABI 兼容策略在 v1.15 自相矛盾，且导出计数已经过时

- 证据：`docs/desktop-ffi-v1.md:30-40` 的规则 2 写「**改签名** = 主版本 +1」，
  而 v1.15 给 `nycdesk_send_text` **加了一个参数**（`nycdesk_ffi.h:278-280` 五个入参 vs
  v1.14 的四个），文档自己在 `:22-27` 承认「第五个入参会被忽略 → 主版本号未变」。
  另外 `docs/desktop-ffi-v1.md:610` 写「共 42 个导出函数」，头文件实际是 54 个
  （`grep -c NYCDESK_FFI_API native/ffi/nycdesk_ffi.h` = 57，减去 3 个宏定义）。
- 根因：v1.15 的需求（同一次物理按键的去重凭据）落在一条已冻结的导出上，"加 `*_ex` 变体"
  （规则 3）比加参数贵，于是选了加参数。它在 x64 SysV/MS 调用约定下**恰好**安全：多出来的实参
  放在 r9，老 DLL 不读它。但这条推理依赖调用约定，不依赖契约。
- 影响：今天不出错，但"major 相同即可加载"这条承诺从此有了一个例外，而例外只写在版本注释里，
  没写进 §1 的规则。下一个想加参数的人会照抄这个先例。Dart 侧 `ffi.dart:345-346` 的
  `_SendTextDart` 已经按 5 参声明，任何非 x64 目标（ARM64 Windows）都会踩。
- 修法：把 §1 规则 2 改成如实的两种：**末尾追加参数 = 次版本 +1，且调用方必须能容忍老 DLL
  忽略多余实参（仅在调用约定允许时成立，Windows x64 可以，ARM64 需要重新评估）**；
  或补一个 `nycdesk_send_text_ex` 并把老入口标成 deprecated。同一处把导出计数改成 54，
  并说明"计数以头文件为准，本节只列分组"。
- 工作量：S
- 验证：`native/win_media/tests/ffi_smoke_test.cpp` 里的 ABI 断言旁加一条：遍历
  `nycdesk_ffi.h` 的导出名单逐个 `GetProcAddress`，数量必须等于文档里的数字。这条能红能绿。

---

## 2. 渲染管线（D3D11 共享纹理 / 设备生命周期）

### [P1] 共享纹理没有 keyed mutex——只有 `Flush()`，跨设备同步是"希望"而不是保证

- 证据：`native/win_media/render_win.cpp:367` 创建时只加 legacy 共享标志：

```cpp
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
```

  `grep -rn "KeyedMutex\|AcquireSync\|ReleaseSync\|SHARED_KEYEDMUTEX" native/ apps/desktop_ui/windows/`
  **零命中**。写完之后靠 `EndDraw()` 里的 `bundle_.context->Flush()`（`render_win.cpp:308`）
  与 `PresentBgra` 里那句 `bundle_.context->Flush()`（`:433`）提交工作。

- 根因：`D3D11_CREATE_DEVICE` 在这里出现了**至少两个设备**——FFI 渲染器自己的
  （`render_win.cpp:124`，`CreateDeviceBundle(-1, ...)`）、`native_texture_bridge.cpp:152` 为
  验权建的、以及 ANGLE 自己的。两个不同的 `ID3D11Device` 之间访问同一张共享资源，D3D11 不提供
  隐式同步；`Flush()` 只是"把命令提交给驱动"，不构成"让对方看到完成"。任务书里写的
  "keyed mutex" 在这份代码里**不存在**，§8 的表述要按这个事实改。
- 影响：正常情况下驱动在同一适配器上会把两条命令流串起来，所以肉眼看不到问题；但撕裂/半帧
  在两条会造成可观测的错：高帧率 + 大分辨率时偶发下半屏是上一帧，以及 TDR 之后
  ANGLE 仍可能读到旧内容而不报错。这类故障最难查的原因正是"它大部分时候是对的"。
- 修法：这里**不能**简单加 `D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX`——ANGLE 那条
  `EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE` 路径不会 `AcquireSync`，加了反而死锁。
  可行的是双缓冲：建两张共享纹理轮换写入，并把"当前要显示哪一张"经
  `nycdesk_texture_shared_handle` 暴露出去（引擎纹理随之重注册）。代价是一次 resize 级别的
  重注册，与今天"首帧尺寸变化时重注册"是同一条既有路径（`ffi_pairing_gateway.dart:543-600`），
  不是新机制。**如果不做**，至少要把 §8 改成如实口径："本端不提供跨设备同步，
  依赖驱动在同一适配器上的顺序提交；已知会在大分辨率高帧率下偶发半帧"。
- 工作量：L（双缓冲）/ S（只改文档口径）
- 验证：双缓冲的判据是压力用例——1920×1080 60fps 连续 10 分钟，每帧回读共享纹理的内容哈希
  必须始终等于某个完整帧的哈希（现在没有这条用例，所以先做文档口径，把这条件为已知边界）。

### [P1] 设备丢失在渲染热路径上完全不可观测，且全仓没有重建设备的路径

- 证据：`native/win_media/render_win.cpp:429-436`（0.3 之后的常态分支：帧与纹理同尺寸）

```cpp
    if (frame.width == width_ && frame.height == height_) {
      bundle_.context->CopySubresourceRegion(shared_.Get(), 0, 0, 0, 0, upload_tex_.Get(), 0, &box);
      bundle_.context->Flush();
      last_failure_ = win::FrameFailure::kNone;
      return Status::Ok;
    }
```

  `UpdateSubresource`（`:427`）/ `CopySubresourceRegion` / `Draw` / `Flush` 全部返回 `void`；
  `grep -rn GetDeviceRemovedReason native/` 为空；全仓唯一产出 `kDeviceLost` 的地方是
  `Map` 失败的 `PublishFailure`（`render_win.cpp:315-321`），只在 NV12 路径上会走到。

- 根因：D3D11 在设备被移除之后把后续调用变成**空操作**而不报错，所以"不查返回值"这条捷径在
  正常日子里完全看不出后果，代码就一直这么写着。同一文件已经有 `PublishFailure` 这个正确形状，
  只是常态路径没走它。
- 影响：TDR（驱动超时复位）、eGPU 热拔、远程桌面切 GPU、驱动更新之后，`Present` 继续返回 Ok、
  继续触发 `FRAME_READY`，上层照常 `markFrame`，远端看到的是**最后一帧永久定格**；
  而 UI 的"黑屏必须能被解释"（`desktop_native.dart:60-66`）一句都触发不了，因为
  `FRAME_FAILED` 压根没发。这正好是 §0 第 3 条。
- 修法：两件事。(1) `Present` 返回前对 `bundle_.device->GetDeviceRemovedReason()` 判一次，
  非 `S_OK` 就 `last_failure_ = kDeviceLost` 并返回 `Status::Internal`——一行，覆盖所有路径。
  (2) 给 `WinVideoRenderer` 加一条重建入口（`ReleaseTargets + bundle_.Reset +
  CreateDeviceBundle(-1, &bundle_)`），由会话层在收到 `NYCDESK_FRAME_REASON_DEVICE_LOST` 时
  调**一次**（带一次性上限，不要在 `Present` 里自旋重建，那会与引擎纹理注册打架）。
  没有 (1) 的话 (2) 永远触发不了；只有 (1) 没有 (2)，用户至少能从"画面卡住"变成
  "请断开后重连"——已经是净改善。
- 工作量：M
- 验证：给渲染器加 test-only 的 `ForceDeviceLostForTest()`，断言"置起后下一次 `Present` 返回
  Internal 且 `RendererLastFrameFailure()==kDeviceLost`，并且**不再**触发 `FRAME_READY`"。
  现在这条会红（Present 仍返回 Ok、FRAME_READY 计数继续涨）。

### [P2] 纹理桥在注销时没有先置 `expired`，引擎异步回调窗口里仍会把已关闭的句柄交出去

- 证据：`apps/desktop_ui/windows/runner/native_texture_bridge.cpp:84-93`

```cpp
void NativeTextureBridge::Unregister(
    int64_t engine_id, const std::shared_ptr<Registration>& registration_ptr) {
  if (texture_registrar_ == nullptr) {
    registration_ptr->expired.store(true);      // ← 只有这条路置
    return;
  }
  auto* context = new UnregisterContext{registration_ptr};
  FlutterDesktopTextureRegistrarUnregisterExternalTexture(
      texture_registrar_, engine_id, OnTextureUnregistered, context);   // ← expired 要等回调才置
}
```

- 根因：`expired` 的作用是让 raster 线程的 `ObtainDescriptor`（`:38-49`）立刻停止供 descriptor，
  但正常注销路径把它挂在引擎的**异步完成回调**（`OnTextureUnregistered`，`:58-64`）上。
  中间这段窗口里 raster 线程仍会拿到 `registration->descriptor`，而它手里的 handle 已经被
  `ReleaseTargets()` 的 `CloseHandle`（`render_win.cpp:694-697`）关掉了。
- 影响：每次 resize（首帧尺寸变化、切屏、用户改窗口大小）都有一个小窗口会让 ANGLE 去
  `OpenSharedResource` 一个已关闭的 legacy 句柄 → 引擎打印 "Binding D3D surface failed"，
  表现为画面上短暂一块黑，或更糟：句柄值被别的资源复用而显示错误内容。
  `ffi_pairing_gateway.dart:537-542` 的注释已经在描述"先 unregister 再 resize 再 register"
  这条顺序，说明症状被观察到过，但根因在 bridge 这一侧。
- 修法：`Unregister` 的第一行无条件 `registration_ptr->expired.store(true);`，再走异步注销。
  一行。
- 工作量：S
- 验证：能在单测里断言——注册后调 `Unregister`，在**回调之前**同步调一次
  `ObtainDescriptor(..., reg.get())`，必须返回 `nullptr`。现在是返回有效指针（红）。

### [P2] Linux 上 `FRAME_FAILED` 永远不会产生，桌面壳的"黑屏必须能被解释"在 Linux 上一句都给不出

- 证据：`native/ffi/ffi_platform.hpp:118-124`

```cpp
inline std::int32_t RendererLastFrameFailure(void* /*renderer*/) noexcept {
  return 0;  // NYCDESK_FRAME_REASON_NONE
}
```

  于是 `ReportFrameFailure`（`nycdesk_ffi.cpp:174-177`）在 Linux 上永远提前返回。

- 根因：Linux 的 CPU 渲染器把失败原因放在 `Present` 的返回值里，`ffi_platform.hpp` 的注释说得很
  清楚。但 **FFI 的落帧 lambda 拿到失败 Status 之后没有别的出口**：
  `nycdesk_ffi.cpp:491-496` 只做 `ReportFrameFailure`，而后者依赖上面那个恒 0 的函数。
  于是"Windows 有原因码、Linux 没有"这个平台差异没有被 `ffi_platform.hpp` 这条纪律覆盖到。
- 影响：Linux 桌面上远端画面不出帧时，UI 只显示黑画面，没有任何原因文案；而 Windows 同一份
  `DesktopFrameFailure`（`desktop_native.dart:69-86`）会告诉你"分辨率超出渲染上限"。
  同一个产品在两个平台上的可诊断性差一档。
- 修法：`ffi_platform.hpp` 的 Linux 分支把 `Present` 的 `Status` 映射成 `FrameFailure`
  已在 `nycdesk_ffi.cpp` 手里——最省事的做法是让落帧 lambda 直接把 `Status` 交给一个新增的
  `ReportFrameFailureFromStatus(state, status)`，Windows 走 `RendererLastFrameFailure`，
  Linux 走 `Status→reason` 映射。改的是 FFI 主文件的 lambda，不动平台层。
- 工作量：S
- 验证：Linux 上用一个"帧尺寸超出 CPU 渲染器上限"的假帧调 `Present`，断言 Dart 侧收到
  `FRAME_FAILED`。现在收不到（红）。

---

## 3. 平台资源生命周期（win_media / 解锁服务 / 主控端）

### [P0] 解锁服务以 LocalSystem 自启，binPath 指向构建/用户可写目录——替换 exe 即 SYSTEM 提权

- 证据：`native/unlock_service/scripts/install-service.cmd:7`

```
set "EXE=%~dp0..\nycdesk_unlock_service.exe"
```

  `native/unlock_service/src/control.cpp:288-294`

```cpp
std::vector<std::vector<std::string>> BuildInstallPlan(const std::string& exe_path) {
  return {
      {"create", kServiceName, "binPath=", exe_path, "start=", "auto",
       "DisplayName=", kServiceDisplayName, "obj=", "LocalSystem"},
```

  同一路径还会被二次执行：`native/unlock_service/src/inject_win.cpp:266` →
  `LaunchUnlockHelper(target_session_, CurrentProcessImagePath(), password, 25000);`

- 根因：安装只做"登记"不做"安装"——全仓没有把 exe 复制到受保护目录这一步
  （`grep -rn "ProgramFiles\|CopyFile" native/unlock_service/` 零命中）。脚本这么写是为了
  "参数只有一份，由 `control.cpp` 的单测钉住"（`install-service.cmd:4-5` 的注释），
  但被转调的对象是构建输出目录里的那个二进制。
- 影响：`start=auto` + `obj=LocalSystem` + 映像在用户可写目录 = 经典服务二进制替换。
  任何能以该目录属主身份写文件的进程把 exe 换掉，下次开机/`sc start` 就以 SYSTEM 执行。
  而且每次解锁请求还会以 SYSTEM 令牌把**同一个路径**下的文件投放进目标会话
  （`helper_win.cpp:313`，`CreateProcessAsUserW`）。用户侧完全无感：服务"正常在跑"。
- 修法：`install` 改成真安装——复制 exe 到 `%ProgramFiles%\NYCDesk\unlock_service\`，
  对该目录设显式 DACL（SYSTEM/Administrators 完全控制、Users 只读），用复制后的路径做
  binPath；安装前用 `GetNamedSecurityInfo` 查目标目录是否对 Everyone/Authenticated Users
  可写，可写就拒绝并说明理由。上线前再加 Authenticode 与服务启动时的映像路径自检。
- 工作量：M
- 验证：装完 `sc qc NYCDeskInput` 的 `BINARY_PATH_NAME` 必须落在 `%ProgramFiles%`；
  `icacls` 该目录只允许 SYSTEM/Administrators 写。反证：把旧路径下的 exe 改名后
  `sc start` 必须仍成功（说明不再依赖原目录）；修复前同样操作会让服务在下一次启动时
  执行被换掉的文件。

### [P1] 编码器输出 sample 不记账：报小 `cbSize` 的 MFT 从第一帧之后永久无输出

- 证据：`native/win_media/encoder_mf.cpp:717-730`

```cpp
        transform_.Get(), "encoder_mf", [this](DWORD cb_size, IMFSample** sample) -> Status {
          if (output_sample_) {
            *sample = output_sample_.Get();
            return Status::Ok;
          }
          const DWORD requested = (cb_size >= nv12_size_) ? cb_size : static_cast<DWORD>(nv12_size_);
```

- 根因：解码器那条路做了记账（`decoder_mf.cpp:246-270` 的 `output_capacity_`、
  `:419-422` 产出后 `SetCurrentLength(0)`），编码器两条都没做：`MfH264Encoder` 没有容量成员，
  复用条件只看"有没有 sample"不看"够不够大"，也不清当前长度。`:513` 那句注释
  「有些 MFT 报的 cbSize 偏小，PumpOutput 分配时取 max(...)」只在**第一次**建 sample 时成立。
- 影响：首个 sample 按偏小 `cbSize` 建出来之后，更大的帧（关键帧最典型）返回
  `MF_E_BUFFERTOOSMALL`；`DrainOutputs` 的返回值被 `DrainPending` 吞掉
  （`mf_common.hpp:566-573`），`Encode` 仍返回 Ok。症状是"编码器一直吃帧、一个包都不出"，
  码率/包计数恒 0，而所有 Status 都是成功——最难受的那种失败。
- 修法：加 `ComPtr<IMFMediaBuffer> output_buffer_` 与 `DWORD output_capacity_`，
  复用条件改成 `output_sample_ && output_capacity_ >= max(cb_size, nv12_size_)`，
  产出后与复用前都 `SetCurrentLength(0)`。
- 工作量：S
- 验证：ctest 注入一个"第一次 `GetOutputStreamInfo` 报 1KB、之后报 `nv12_size_*2`"的假 MFT，
  断言第 N 帧能 `TakePacket` 出包。现在第 N 帧起 `frames_encoded` 恒 0（红）。

### [P1] 摄像头采集线程遇错静默退出，`running_` 仍为 true："摄像头已开启"但永远没有新帧

- 证据：`native/win_media/camera_mf.cpp:445-452`

```cpp
      const HRESULT hr = reader_->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr,
                                             &flags, &timestamp, sample.GetAddressOf());
      if (FAILED(hr)) {
        OutputDebugStringA("[nycdesk][camera] ReadSample failed\n");
        break;
      }
```

- 根因：`ReadLoop` 是唯一知道"设备拔了/源失效"的地方，但它只 `break`，既不置 `running_`、
  也不回传 Status、也没有 last_error 字段。`Acquire`（`camera_mf.cpp:138-153`）在无新帧时按契约
  返回 `Timeout/NotFound`，而这两个值的语义恰好是"静态画面，正常"。开流阶段刻意把失败分成
  `Denied/Busy/Failed`（`:423-439`），**运行期**却丢了这条通道。
- 影响：摄像头热拔或 MF 源失效之后，会话层每拍调 `Acquire` 拿 `Timeout`，UI 侧开关仍显示开着，
  主控端看到的是一张冻结/全黑的摄像头画面，日志里只有一行 `OutputDebugString`（Release 下要用
  DbgView 才看得见）。没有任何路径能触发重新 `Init`。
- 修法：`ReadLoop` 失败分支写 `std::atomic<int32_t> last_error_` + `running_.store(false)`；
  `Acquire` 在 `!running_ && last_error_ != 0` 时返回 `Status::IoError`（`Timeout` 只留给
  "这一拍没新帧"），让会话层的重建逻辑能接手。
- 工作量：S
- 验证：ctest 用假 SourceReader（或同级 test-only 钩子）让 `ReadSample` 返回
  `MF_E_DEVICE_INVALIDATED`，断言下一次 `Acquire` 返回 `IoError` 且 `running()==false`。
  现在是 `NotFound` 且 running 为 true（红）。

### [P2] 隐私遮罩首次建窗失败后线程不收拾，功能永久不可用

- 证据：`native/win_media/session_control_win.cpp:192-200`

```cpp
  g_overlay.thread = std::thread(RunOverlayThread);
  const DWORD waited = WaitForSingleObject(g_overlay.ready, 5000);
  if (waited != WAIT_OBJECT_0 || g_overlay.hwnd.load() == nullptr) {
    if (g_overlay.last_error.load() == 0) {
      g_overlay.last_error.store(...);
    }
    return false;
```

- 根因：失败分支既不 `Stop`/`join` 线程（对照组 `WatchLockState:444-452` 调了
  `StopWatchThread()`），也不清 `last_error`，留下"`thread.joinable()==true` 且
  `hwnd==nullptr`"这个状态；而 `EnsureOverlayWindow:183-186` 对它的判定是"线程还在但窗口没了
  → 不重开"。
- 影响：一次建窗失败（会话正在切换、桌面受限、DPI/窗口站异常）就把 `SetPrivacyScreen`
  永久钉在 Failed，**包括关闭方向**——如果此前遮罩已显示，本地屏幕会一直黑着，只有结束会话
  才恢复。这是"隐私屏关不掉"的直接来源。
- 修法：失败时按 `WatchLockState` 的写法收尾（`StopWatchThread()` + 清 `last_error`），
  并给 `OverlayWindow` 加 `std::atomic<bool> thread_done` 让
  `EnsureOverlayWindow` 能区分"已退出"与"还在启动"。
- 工作量：S
- 验证：探针把 `CreateWindowExW` 打成失败，断言第二次 `SetPrivacyScreen(true)` 仍会重新尝试，
  且 `SetPrivacyScreen(false)` 返回 Applied。现在第二次恒 false（红）。

### [P2] GDI 捕获：`CreateDIBSection` 给出非空 bitmap 但空像素指针时漏 `DeleteObject`

- 证据：`native/win_media/capture_gdi.cpp:105-109`

```cpp
  HBITMAP bitmap = ::CreateDIBSection(screen_dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap == nullptr || bits == nullptr) {
    return Status::Internal;
  }
```

- 根因：两个失败被合并成一个 `return`，但只有 `bitmap == nullptr` 时不需要清理。同一件事在
  `frame_scaler_gdi.cpp:71-77` 是分开处理的。
- 影响：这条路径只在"位图建成但像素映射失败"（虚拟内存压力、GDI 句柄逼近 10000）时走，
  而那正是 GDI 句柄已经紧张的时候；失败重试继续叠加对象，把一个可恢复的失败变成 `BitBlt`
  永久失败。
- 修法：拆成两个判断，`bitmap != nullptr && bits == nullptr` 时先 `DeleteObject(bitmap)`。
- 工作量：S
- 验证：test-only 注入点放在 `CreateDIBSection` 之后，断言 `GetGuiResources(GR_GDIOBJECTS)`
  不随轮次增长。现在每轮 +1（红）。

### [P2] 其余资源项（同一类，逐条独立可修）

| 位置 | 症状 | 修法 | 量 |
|---|---|---|---|
| `capture_wgc.cpp:455-461` | `CreateCaptureSession` 失败只 `Reset` 不 `Close`，帧池的 3 张 GPU 表面要等 WinRT finalizer | 照 `Shutdown:653-663` 的写法 `CloseObject+Reset` | S |
| `capture_wgc.cpp:396-404` | `get_Size` 失败后 `item_` 已 `Attach`，每轮漏一个内核句柄 | 失败分支 `ReleaseItem()` | S |
| `capture_dxgi.cpp:118/174/206` | `pending_release_` 从没被置 true，`Shutdown` 的 `ReleaseFrame` 兜底是死代码 | `AcquireNextFrame` 成功后立刻置 true | S |
| `session_wakelock.cpp:12-15` | `Depth()` 是进程级 `static` 而 `SetThreadExecutionState` 按线程生效 | 改 `thread_local` | S |
| `local_input_win.cpp:233-241` | `Stop()` 从回调里 detach 后无退出握手，对象可能已释放 | 只置标志 + `PostMessageW(WM_CLOSE)`，由线程自己收尾 | M |
| `session_control_win.cpp:604-610` | `StopWatchThread` 无自身线程判定，从锁屏回调里停会 self-join | 抄 `local_input_win.cpp:233-241` 的自身判定 | S |
| `tls_schannel_server_core.cpp:104-140` | `EphemeralIdentity::Create` 可重入，覆盖 `key_` 后遗留持久 CNG 容器 | 入口先 `Reset()` 清旧 | S |

> `session_wakelock` 那条值得单说：类注释自己写的是「构造与析构必须在同一线程上」，
> 但计数是进程级的，于是第二层实例在**另一个**线程上构造时根本不会置请求，`active_` 却记成
> true。会话重建换线程之后，显示器照常省电、远端画面定格——正是这段代码本意要防的症状。

### [P0] 客户端不认服务端：口令在命名管道里是明文，管道名抢占即可窃取 Windows 账户口令

- 证据：`native/unlock_service/src/pipe_win.cpp:358-360` 客户端只 `CreateFileW` 打开管道，
  对端身份零校验（全仓 `grep "GetNamedPipeServerProcessId\|WinVerifyTrust"` 零命中）；
  `native/unlock_service/src/protocol.cpp:215-216` 把口令按「u16 长度 + 原始字节」塞进帧体，
  而 `Seal()`（`:69-89`）只加 HMAC 不加密。
  `docs/service-ipc-preprint.md:38` 的 T-2 控制项原文要求「校验服务端 PID 的映像路径与签名」——
  那一半从来没实现。
- 根因：HMAC 提供的是完整性，密钥来自一个**该会话用户可读**的文件（`icacls` 实测
  `session-1.key` 的 DACL = `OWNER RIGHTS:(F) + SYSTEM:(F)`）。于是"验签"只能挡住别的用户，
  挡不住同一用户或抢占管道名的进程。设计稿把这件事拆成 T-1（服务验客户端）与 T-2（客户端验服务），
  实现只做了 T-1。
- 影响：`service_win.cpp:227-230` 在两次连接之间会重建管道实例，这个窗口里任何本机进程都能先
  占住 `\\.\pipe\nycdesk-input-<session>`（自建管道可以给 Everyone 可连的 DACL）。客户端连上去
  之后把**明文口令**写进帧，攻击者不需要密钥就能从 `body+2` 读出账户口令。用户侧看到的只是
  `bad_response` /「助手服务回了无法识别的响应」（`session_control_win.cpp:584-586`）。
- 修法：两件都做，第二件单独也能挡住窃取。(1) 口令不裸传：用已有 32 字节会话密钥派生 AEAD
  （AES-GCM 或 ChaCha20-Poly1305，AAD = 帧头），体里只存密文；(2) 服务端认证：
  `GetNamedPipeServerProcessId` + `QueryFullProcessImageNameW` 比对安装目录，再叠 Authenticode。
- 工作量：M / M
- 验证：加一个假传输层用例——伪造一个不验签的"假服务端"接收帧，断言帧体里**不含**口令字节
  （现在会含）。这是能红能绿的判据，不需要真机。

### [P2] 解锁服务其余条目（同一主题，逐条独立）

| 位置 | 症状 | 修法 | 量 |
|---|---|---|---|
| `service_win.cpp:157-162` | 读超时被当"对端还没说完"直接 `continue`，连上不说话就能永久占住唯一管道实例；合法宿主拿到 `ERROR_SEM_TIMEOUT` | 加连接级空闲上限（连续 3 次超时或 15s 内无完整帧就断开） | S |
| `service_win.cpp:184-196` | 会话号只在建管道前算一次且 `ConnectNamedPipe` 用 `INFINITE`：注销/切换用户后服务仍挂在旧会话的管道名上，远程解锁静默失效而 `status` 仍报 `available=true` | 有限等待 + 每轮重算会话号，或 `WTSRegisterSessionNotification` 主动重建 | S |
| `control.cpp:306-308` + `service_win.cpp:333-337` | `uninstall` 遇 `sc stop` 返回 1062（已停止）即整体失败，服务仍注册着、下次开机照起；密钥目录从不清理 | stop 的 1062/1063 视为成功继续；或改走 `StopService`/`DeleteService` API；卸载后按前缀删 `session-*.key` | S |
| `service_win.cpp:156` + `protocol.cpp:371-377` | 重放守卫按连接重建，序号又从 1 起，跨连接重放挡不住 | 把 `last_` 提到连接之外，或连接起点带服务下发 nonce | S |
| `client.cpp:243` | 解锁失败只有计数没有上限，服务成了"在线口令预言机"，还会触发账户锁定策略把用户关在门外 | 连续 N 次失败后指数退避并回 `Unavailable` | M |
| `inject_win.cpp:115-119` vs `service_win.cpp:34-42` | 注入拒绝的唯一机读日志写 stderr，服务进程没有控制台，写入静默失败 | 统一走 `LogLine` 出口 + `ReportEvent` | S |

### [P1] 主控客户端把所有会话失败一律归为 exit 1：安全类错误与网络故障在退出码上不可分

- 证据：`native/client/main.cpp:1409` `return nycdesk::IsOk(status) ? 0 : 1;`；而
  `docs/endpoint-config.md:77-79` 明确要求 `TLS_PIN_MISMATCH` / `TLS_CHAIN_INCOMPLETE` 是 **3**
  （"被安全策略拒"），其余才是 1。被控端已经做对了（`native/host/main.cpp:950` 的
  `return 3; // 3 = 被安全策略拒`），主控端没有。
  `native/client/main.cpp:1157-1165` 更彻底：`IDENTITY_CHANGED` 只打印一行然后"继续直连"，
  把一次明确的身份拒绝降级成后面某个 TLS 失败。
- 根因：`main()` 的分类停在 `RunClient` 的返回值上，没有落到 `Status::PinMismatch` /
  `ChainIncomplete` / `AccessDenied` 这一层。这正是 CREW.md 记的 NYCD-34 / NYCD-40 那条病在
  **主控端入口**上的复现：安全错误被分类逻辑洗掉。
- 影响：运维脚本无法按退出码区分"证书被换/身份变更"和"网线掉了"，只会重试一个永远不会成功的
  连接，而真正的处置（重新配对、换 pin）永远不会被触发。`--help`（`main.cpp:121-174`）也没有
  退出码一节可对照。
- 修法：在 `main.cpp:1409` 之前加一次分类——`PinMismatch` / `ChainIncomplete` / `AccessDenied`
  以及 `identity_changed` → 3；`InvalidArgument` → 2；其余 → 1。`identity_changed` 也从"继续直连"
  改成终态退出 3。
- 工作量：S
- 验证：`nycdesk_client --peer-tls-pin <错值>` 必须 exit 3；对照组指向关掉的端口仍 exit 1。
  **两条都要断言**——只测一侧等于没测。

---

## 4. 跨平台差异（linux_media × native/common）

### [P1] evdev 表缺 11 个符号键，而 contract 门禁对"某键在表里根本没有"是盲的

- 证据：`native/linux_media/keymap_evdev.cpp` 共 74 条表项，`grep` 不到
  `0x000C`(minus) / `0x000D`(equal) / `0x001A`([) / `0x001B`(]) / `0x0027`(;) / `0x0028`(') /
  `0x0029`(`${'`}) / `0x002B`(\) / `0x0033`(,) / `0x0034`(.) / `0x0035`(/) 中的任何一个。
  而夹具里有它们：`tests/fixtures/keymap/scancode_contract.json:260` 的
  `{"key":"minus","set1":"0x000C","dart":["minus"],"kotlin_chars":[[...]]}` —— **没有 `evdev` 字段**。
  门禁 `tools/ci/check_scancodes.py:262` 只对 fixture 里登记了的端逐条核对。
- 根因：三端表与 fixture 的对账是**单向**的（fixture 登记了什么才查什么），所以"该有的没有"
  永远不红。Windows 不受影响是因为它注入走原始扫描码交给 OS 翻译（`input_win.cpp:512-514`），
  只有 Linux 需要自己维护这张表。
- 影响：Linux 被控端上 `- = [ ] \ ; ' , . /` 与反引号**全部丢键**。
  `TryScanCodeToEvdev` 返回 `NotFound`，调用方按约定丢弃。这些是写代码、写路径、输 IP 最常用的键，
  而症状是"Linux 这台打字少字符"，门禁全绿，排查会跑到主控端键盘布局上去。
- 修法：补 11 条映射（`0x000C→12 KEY_MINUS` … `0x0035→53 KEY_SLASH`）；fixture 补 `evdev` 字段；
  **并且**把门禁补上反向的一半：fixture 里 `dart` 有的键，`evdev` 必须也有，除非该条显式写
  `"evdev_absent": "<理由>"`。没有第三步，前两步只修这一次。
- 工作量：M
- 验证：`ctest -R keymap_evdev` 加 11 条 `TryScanCodeToEvdev(...)==Ok`；门禁侧用 `--selftest`：
  故意删掉一条 evdev 表项，`check_scancodes.py` 必须红。

### [P1] Linux 宿主在 XTest 不可用时照样打 `input_authorization=granted`

- 证据：`native/host/main.cpp:1357` 取 `input_authorized = allow_input && !no_input;`，
  而 Linux 的 `PlatformInjectGateOpen()` 恒 `return true`（`native/host/main.cpp:86-91`）；
  `LinuxMediaEngine::Init` 又刻意丢弃注入后端的建连结果
  （`native/linux_media/media_engine_linux.cpp:178` 的 `(void)state.input.Init();`）。
- 根因：授权行只反映"命令行开了哪几个开关"，没有任何一处把"XTest 能不能连上"算进去。
  "后端没起来"只留在 `input_xtest.cpp:164` 的 `detail[160]` 里，而 `detail()` 全仓只有测试读过一次。
- 影响：没有 `DISPLAY` 的 Linux 被控端启动即打印 `granted`，主控端显示"输入已开启"，
  之后每次点击都返回 IoError/NotSupported。这正是本仓库自己写的两条纪律的反面
  （`input_xtest.hpp:27-28`「绝不报告成功但一个字都没打出去」）。
- 修法：`media::InputBackend` 加 `virtual bool ready() const noexcept`（Windows 恒 true，
  `XTestInputBackend` 返回 `impl_->usable()`，它已有 `ready()`，见 `input_xtest.hpp:79`）；
  `main.cpp:1357` 把它算进 `input_authorized`，失败时打
  `input_authorization=denied reason=xtest_unavailable` 并把 `detail()` 写到 stderr。
- 工作量：S
- 验证：`unsetenv("DISPLAY")` 下起 host，断言 stdout 有 `denied`；对照组设好 DISPLAY 断言
  `granted`。**两条都要断言**——只断言 denied 会被"什么都没打印"满足。

### [P1] 文本注入借用的 keycode 不进 `pressed_keys`：抬起失败就卡键，`ReleaseAll` 兜不住

- 证据：`native/linux_media/input_xtest.cpp:557-562` 用 `state.FakeKey(spare, true/false)`
  直通，而 `ReleaseAll` 只遍历 `state.pressed_keys`（`:589`）；`Key()`（`:506-521`）按下后会记账，
  `Text()` 绕过了这本账。失败时 `state.RestoreSpareKeysym()` 把 keycode 清回 `NoSymbol`，
  而 X 那边这个键**逻辑上仍按着**。
- 根因：两条注入路径只有一条维护了"我按下了什么"，因为 `Text()` 是后加的。
- 影响：`session.text` 打一整段时若某个字符的抬起失败，那颗 keycode 会一直处于按下态直到进程
  退出，之后所有按键被"隐形的按下键"污染（stuck Ctrl 的效果）；日志只有一行
  `failed to restore the borrowed keycode mapping`，不提"有个键还按着"。
- 修法：`Text()` 按下成功后记进 `pressed_keys`，抬起成功后 erase（与 `Key()` 抽成共用的
  `PressKey/ReleaseKey`）；失败路径**先还原映射再抬键**（反了就是抬一个 `NoSymbol` 键，X 不认）。
  `ReleaseAll()` 在某个键释放失败时不要把两个数组全清空（`:592-593`、`:601-602`），
  保留失败项供下次重试——`host_runner.cpp:205-216` 的 `release_all` 只释放一次，第一次失败就没有
  第二次机会。
- 工作量：S
- 验证：用"第 N 次 `XTestFakeKeyEvent` 返回 0"的假 backend 造抬起失败，断言失败路径结束后
  `pressed_keys` 仍含该 keycode。现有用例 `xtest_backend_test.cpp:299` 只覆盖成功路径。

### [P1] CPU 渲染器每帧重新分配并清零整帧缓冲（1080p@30 白烧约 250 MB/s 的 memset）

- 证据：`native/linux_media/render_cpu.cpp:57/72/106`

```cpp
  std::vector<std::uint8_t> converted;                       // 每帧新建
  converted.resize(static_cast<std::size_t>(stride) * height); // resize 值初始化 = 整帧清零
  ...
  impl_->rgba = std::move(converted);                        // 旧缓冲在这里析构
```

  对照 `native/linux_media/frame_scaler_cpu.hpp:38` 自己的纪律：「目标缓冲按尺寸复用：每次 Scale
  都重新分配会在 30fps 下把分配器打满」。
- 根因：`Impl` 里已经有 `rgba` 成员，但 `Present` 先在栈上造一份、写完再 move 进去。
  `resize` 对新增元素值初始化，随后转换又把每个字节写一遍——清零 100% 是废的；
  move 赋值还释放上一帧的容量，于是每帧一次 8 MB malloc+free。这条路径在
  `nycdesk_ffi.cpp:493` 的每帧回调上，不是冷路径。
- 影响：1080p@30 每秒约 249 MB 清零 + 249 MB 分配器往返（真实拷贝量也只是 249 MB，
  等于把热路径内存带宽翻倍）；4K 上更容易出 `bad_alloc` 或明显帧抖动。
- 修法：尺寸变化时才 `assign(bytes, 0)`，之后就地 `Nv12ToRgba(..., impl_->rgba.data(), ...)`，
  锁内只更新 `info`。不想让 UI 线程被整帧转换挡住就双缓冲（锁内只 swap）。
- 工作量：S（就地写）/ M（双缓冲）
- 验证：连续 Present 100 帧同尺寸，断言内部缓冲 `data()` 在第二帧后不再变化。判据是地址稳定。

### [P1] Reliable 车道的背压在注释里存在、代码里不存在

- 证据：`native/common/src/transport/send_queue.cpp:95`

```cpp
  if (cls != SendClass::Reliable) {
    const std::size_t limit = ...;
    if (lane.queued_bytes + payload.size > limit) { ... return Status::Busy; }
  }
```

  而 `native/common/include/nycdesk/transport/send_queue.hpp:93` 写的是「Reliable 不用这个上限：
  宁可让 `Send` 返回 Busy 让调用方重试，也不要静默丢弃」。
- 根因：上限判定被放进 `cls != Reliable` 分支，Reliable 是无条件 `push_back`，`Send()` 恒返回 Ok。
  所有调用方的 `== Status::Busy` 分支（`file_transfer.cpp:579/596/650/921`、
  `client_runner.cpp:1030/1276/1504`）在 Reliable 上是死代码。
- 影响：对端停止读取（慢链路、系统挂起、零窗口）时，持续产生的可靠消息（文件控制帧、
  每 16 条输入的 ack、每帧 viewport ack）无界堆在队列里。单条几十字节不会立刻炸，
  但唯一的刹车是会话结束——而"契约在撒谎"比内存更贵：后来的人按注释写调用方。
- 修法：二选一，不要留着。①给 Reliable 也加字节上限并返回 Busy；②承认"Reliable 无界"，
  改注释，并在 `Pump()` 的统计里加 `reliable_queued_bytes`，让长稳脚本能在涨到 MB 级时报警。
- 工作量：S
- 验证：选①时循环入队到超上限断言 Busy；选②时断言 `SendQueueStats` 里该字段随入队单调增长。

### [P1] X11 像素格式只校验 bpp/depth，不看 TrueColor 与掩码：30 位深屏会静默出错误颜色

- 证据：`native/linux_media/x11_capture.cpp:186-189` 只判
  `image.bits_per_pixel != 32 || image.depth < 24`；而 `native/linux_media/x11_capture.hpp:15`
  承诺的是"像素格式不是 32bpp **TrueColor**"。三个真实要求（visual class、三色掩码
  `0x00FF0000/0x0000FF00/0x000000FF`、`LSBFirst`）一条都没查。
- 根因：`depth == 30`（现代桌面的 10 位色深，bpp 仍 32）能通过 `depth < 24`，随后 10 位通道被
  当 8 位拷进 BGRA8；`PseudoColor`/`DirectColor` 也有 32bpp。
- 影响：这类屏上抓到的帧通道全错（偏暗/偏色），而 `Acquire` 返回 Ok、黑帧检测判成 Content、
  编码照发——用户看到"颜色整个不对"，日志里零线索。
- 修法：补 `byte_order == LSBFirst` 与三个掩码的精确匹配；`Init` 用
  `XMatchVisualInfo(dpy, screen, 24, TrueColor, &vinfo)` 明确选视觉。不满足时返回 NotSupported
  并把实际 bpp/depth/掩码拼一行 `Note`，否则"不支持"与"没抓帧"在日志里还是分不开。
- 工作量：S
- 验证：构造一个 `byte_order = MSBFirst` / `depth = 30` 的 `XImage` 断言返回 NotSupported。
  Xvfb 报不了 30 位，这条只能靠构造。

### [P2] 未抽进 `native/common` 的成对实现（按"两边注释都声称是同一规则"筛选）

| 逻辑 | Windows | Linux | 现状 |
|---|---|---|---|
| 显示器排序编号（wire 契约 `DisplayInfo.id`） | `display_win.cpp:52` | `display_enum.cpp:138` | 两份 `MonitorOrder` + 两份编号循环，两边注释都写"同一规则"；改一边另一边的单测照样绿 |
| 滚轮 wire→格数 | `wheel_axis.hpp:26`（恒等，留给 OS 累计） | `input_xtest.cpp:37`（向上取整） | 语义**有意**不同但没写进任何契约；用户感受是"连 Windows 滚得慢、连 Linux 滚得飞快" |
| NV12→RGBA | — | `common/src/media/nv12_to_rgba.cpp:51` vs `common/src/session/client_runner.cpp:194` | 都在 common，一份定点四舍五入、一份浮点截断；`--save-frame` 的 BMP 与屏幕上画面逐像素不一致 |

**已核实为一致、不需要改的两处**（免得后来的人重复怀疑）：
`frame.display_id` 的 0→真实 id 归一（`x11_capture.cpp:265-266/316` 对
`capture_wgc.cpp:309-310`）；`ComputeScaledSize` / `ComputeViewportCrop` 只有一份（common），
两个平台都只做 OS 侧重采样。

**`FrameScalerBase` 的结论**：抽取本身是成立的——两个平台的实现都只负责"把 BGRA 源重采样到目标
尺寸"，尺寸数学在 common 的 `frame_scale.cpp` 里只有一份。真正没抽干净的是上面表格第一行
（显示器排序），那是纯逻辑、与 GPU 无关，却被两个平台各自实现。

### [P2] 其余 Linux 侧条目

| 位置 | 症状 | 修法 | 量 |
|---|---|---|---|
| `x11_capture.cpp:268-274` | SHM 起不来只静默退化，日志里 `capture_level=x11_shm` 一切正常，实际每帧多一次 8 MB `XGetImage` | `Init` 里打一行 `capture_shm active=0 reason=<StatusName>`（失败节流到一次） | S |
| `display_enum.cpp:177` + `host_runner.cpp:982` | 屏表每秒新开一次 `XOpenDisplay`（无超时）；X server 半死时会话循环卡在系统调用里，断开/看门狗全部失效 | 降成 5s 或 RandR 事件驱动 + 缓存 | M |
| `encoder_openh264.cpp:400` | OpenH264 永不返回 Busy，`host_runner.cpp:1815` 的重试分支是死代码；`payloads_` 无上界 | 加 `kMaxPendingPackets` 上限并返回 Busy，与 MF 语义对齐 | S |
| `encoder_openh264.cpp:194` vs `host_runner.cpp:1402` | 取偶被下沉到编码器内部，ack 报的尺寸比实际编码尺寸大 1 列/行 | 算 `sent.out_*` 之前统一过一次取偶，或让 `Configure` 回填实际尺寸 | S |
| `media_engine_linux.cpp` 无 `session_control_*` / `*wakelock*` | Linux 没有会话控制后端也没有电源抑制；锁屏/隐私屏回 `CAPABILITY_UNSUPPORTED`（诚实），但没写进 README 的"剩余阻塞" | 按 `camera_backend_linux.cpp` 的形态补一个显式 NotSupported 后端 + 文档；wakelock 用 `XScreenSaverSuspend` 或 xdg-portal Inhibit | S / M |

---

## 5. 桌面 UI 状态机

### [P0] 右键与中键一律被当成左键发到远端

- 证据：`apps/desktop_ui/lib/src/session/session_shell_page.dart:1863-1870`（`_onDown`）与
  `:1877-1888`（`_onUp`）

```dart
    _leftDown = true;
    widget.onInput(
      const DesktopInputEvent(
        kind: desktopInputMouseButton,
        button: desktopButtonLeft,
        down: true,
      ),
    );
```

  `_onUp` 同样无条件发 `desktopButtonLeft` + `down: false`。
  `desktopButtonRight` / `desktopButtonMiddle` 定义在 `desktop_native.dart:105-106`，
  `grep -rn "desktopButtonRight\|desktopButtonMiddle\|kSecondaryMouseButton\|onSecondaryTap" apps/desktop_ui/lib/`
  **只命中这两行定义本身**。视频区的 `Listener`（`:1898-1904`）只挂了
  `onPointerDown/Move/Up/Cancel/Signal`，没有次级键分支。
- 根因：`_onDown` 里唯一的按键分类是"可平移时把中键挑出来做本地手势"，其余一律当作左键。
  右键由于 Flutter 的 `Listener` 不区分（`PointerDownEvent.buttons` 里带的是
  `kSecondaryMouseButton`），需要显式读位才分得出来，这一支从来没写。
- 影响：**每一次右键都变成远端的一次左键点击**。右键菜单永远打不开；更糟的是那个左键落在
  用户想右键的位置上——可能触发按钮、选中文件、移动焦点。中键在内容未溢出时同样是左键。
  这是本次审查里唯一一条"每个用户每次使用都会撞上"的功能错误。
- 修法：`_onDown/_onUp` 按 `event.buttons` 分派（`kPrimaryMouseButton`→1、
  `kSecondaryMouseButton`→2、`kMiddleMouseButton`→3），用一个 `Set<int>` 维护已按下集合，
  每个 up 只抬它自己那一颗；`onCaptureRequest` 仍然只在主键上触发（右键不该抢键盘捕获）。
  中键的"本地平移"分支保留，但只在 `canPan` 成立时优先。
- 工作量：S（半天内可完成，改变量最小、用户感知最大）
- 验证：widget 测试注入 `PointerDownEvent(buttons: kSecondaryMouseButton)`，
  断言发出的 `DesktopInputEvent.button == desktopButtonRight`；再注入中键断言为 3。
  现在两条都会红（都是 1）。

### [P1] 远端分辨率变化触发纹理重建时，把 `selectedDisplayId` 与屏表一起清成默认值

- 证据：`apps/desktop_ui/lib/src/pairing/ffi_pairing_gateway.dart:585-590`

```dart
      _live.value = SessionLiveState(
        textureId: engineId ?? _live.value.textureId,
        remoteWidth: width,
        remoteHeight: height,
        frameError: _live.value.frameError,
      );
```

- 根因：这里新建 `SessionLiveState` 而不是 `copyWith`，于是 `displays`、
  `selectedDisplayId`、`remoteCursorBaked`、`inputRejected`、`inputDeliveryErrors`、`inputRttMs`、
  `receivedFps` 全部回默认值（`pairing_gateway.dart:168-180` 的构造默认）。
  `_pollDisplays` 只在屏表**内容变化**时写回，所以清掉之后恢复不了。
- 影响：切到分辨率不同的副屏、或远端改分辨率 → 首帧尺寸变化 → 重建 → 界面"目标屏"跳回主屏，
  而 DLL 的 `selected_display` 仍是副屏：**用户看着 A 屏操作，落点在 B 屏**，多屏选择入口也一起
  消失。这与 §0 讲的"UI 状态与真实状态不一致"是同一类，只是由一次正常的布局事件触发。
- 修法：改成 `_live.value = _live.value.copyWith(textureId: ..., remoteWidth: ..., remoteHeight: ...)`。
- 工作量：S
- 验证：pair → emit 1920×1080 → `selectDisplay(2)` → 再 emit 2560×1440，
  断言 `selectedDisplayId` 仍为 2、`displays` 仍非空。现在两条都会红。

### [P1] 屏表两问之间变多时，Dart 按回填后的 count 读，越过 arena 分配的行数

- 证据：`apps/desktop_ui/lib/native/ffi.dart:1192-1197`

```dart
final Pointer<NycdeskDisplayInfo> rows = arena<NycdeskDisplayInfo>(total);
if (bind(instance, rows, total, count) != nycdeskOk) { return null; }
return <RemoteDisplay>[ for (int index = 0; index < count.value; index++) ...
```

- 根因：C 契约是「`*count` 恒写真实行数，只写前 `min(capacity, 真实行数)` 行」
  （`native/ffi/nycdesk_ffi.cpp:1677-1679`），而 Dart 拿**第二问回填后**的 `count.value` 当读取
  上限，`rows` 却只按第一问的 `total` 分配。这是"两段式快照"契约在调用方一侧被理解反了。
- 影响：拔插屏/被控端换屏表落在两次 FFI 调用之间时，`rows[index]` 读到 arena 之后的堆内存，
  界面出现不存在的屏；`selectDisplay(垃圾 id)` 又被原生放行（只校验 `<= 0xFFFF`，
  `nycdesk_ffi.h:468`）。
- 修法：`final int readable = count.value < total ? count.value : total;`，只循环到 `readable`。
- 工作量：S
- 验证：假后端第一问 count=2、第二问 count=3 且 capacity=2，断言返回长度 ≤ 2。

### [P1] 文件传输的三个动作丢弃原生返回码：失败也显示成"传输中"

- 证据：`apps/desktop_ui/lib/src/transfer/file_transfer_ffi.dart:117-138`
  （`accept` / `reject` / `cancel` 只 `int.tryParse(id)` 后直接调通道，`int` 返回值被丢），
  消费方 `file_transfer.dart:362-379` 只在成功路径推进状态。
- 影响：落盘目录没权限/重名策略失败（`-12` / `-13` / `-3`，正是 NYCD-86 专门为这类失败分的码）
  时条目仍停在 running，永远没有进度也没有原因——v1.18 新增那两个错误码的收益在这里被丢掉了。
- 修法：三个方法返回 `int`，只在 `rc == 0` 推进状态，否则置 failed 并走 `classifyTransferFailure`。
- 工作量：S
- 验证：假通道 `accept` 返回 `-12`，断言条目 state == failed 且文案含"没有权限"。

### [P1] 接管来的宿主永远不会显示"正在被控"

- 证据：`apps/desktop_ui/lib/src/controlled/controlled_session_controller.dart:540-562`
  的 `_adopt` 置 `ControlledPhase.waiting` 且 `_process = null`（拿不到 stdout），
  `:619-642` 的 adopted watch 只轮询 `isAlive`；而**不依赖 stdout** 的
  `nycdesk_session_established` 在整条接管路径上没人读
  （`sessionEstablished` 全仓只在 `ffi_pairing_gateway._awaitHandshake` 里用过）。
- 影响：桌面壳重启后接管一个 CLI 起的宿主（注释承认这是常见路径），远端正在操作本机键鼠时，
  常驻指示条仍写"本机已允许被控，等待控制端接入"——正是本仓库自己称为最危险的那种状态
  （与今天那条「关窗≠停止被控」同一类，方向相反：这次是"在被我控着"说不出来）。
- 修法：接管态下轮询 `sessionEstablished`（有该导出时）+ `inputStats.applied` 增量，
  成立即置 controlling；老 DLL 无导出时文案改成"已接管（无法确认会话状态）"。
- 工作量：M
- 验证：假后端在 adopt 后把 established 置 true，断言一个轮询周期内 phase == controlling。

### [P2] 桌面 UI 其余条目

| 位置 | 症状 | 修法 | 量 |
|---|---|---|---|
| `ffi_pairing_gateway.dart:591-597` | `finally` 里的重入不看 `_attempt`，`disconnect()` 也不清 `_pendingResize`；断开后仍会对已停止实例 resize | `disconnect()` 清 `_pendingResize`；重入前判 generation | S |
| `frame_pull.dart:227/261-275` | `_decoding` 只在解码回调里清，回调丢失即永久冻屏 | 异常也清标记 + 提交时刻 2s 看门狗 | S |
| `file_transfer_ui.dart:139` | `Directory('$home\\Downloads')` 硬编码反斜杠，Linux 上得到 `/home/u\Downloads` | 用 `Platform.pathSeparator` | S |
| `file_transfer_ffi.dart:86-89/141-145` | `FfiFileTransferGateway.dispose()` 全仓无调用点，订阅活到进程结束 | 在 `AppShell.dispose` 调用 | S |
| `desktop_native.dart:320-338` | 并发两条文件传输时事件只带方向，id/名字取自"最新快照"，会串错行 | 事件 payload 带 id，或 `transfer_snapshot(id)` 按 id 取 | M |
| `controlled_page.dart:1057` + controller `:778` | 状态卡"在线"来自端口打开而非信令注册；`signalingOnline` 是死状态 | waiting 标题按 `signalingLinkState` 分档 | S |
| `controlled_session_controller.dart:830/890` | 宿主崩溃原因取"最后一行 stderr"，可能是无关的普通日志 | 归因改读 `lastErrorCode`，stderr 分级 | S |
| `controlled_session_controller.dart:771-776` | "已注入 N 条"每次 `srp_ok` 归零，而宿主计数是累计值 | 不归零，或记首个值做差并写明"本次会话" | S |

---

## 6. 未证实 / 明确不做的

### 文档与实现反向的三处（会直接把人导向已知会坏的路径）

| 位置 | 反向的具体内容 | 后果 |
|---|---|---|
| `native/unlock_service/include/nycdesk/unlock/keyfile.hpp:110-113` | 头文件写「选 LocalAppData 而不是 ProgramData：未提权的宿主必须能写」 | 而 `keyfile.cpp:51-61` 用的是 `%ProgramData%`，且那里的注释写明了「**不能**用 `%LOCALAPPDATA%`：SYSTEM 的 LocalAppData 是 systemprofile 那份，两边读不到同一个文件」。照着反向注释去"修"一次，症状是"服务在跑、管道也通，但每一帧都验签失败" |
| `native/unlock_service/README.md:31-42` | 教人用 `key 30 down` / `mouse move` 在**未锁屏**会话里验证注入 | 而 `inject_guard.cpp:41-46` 要求 `session_locked && IsSecureDesktopName(...)`，今天那条路必然回 `session_not_locked` → exit 5；照着跑必红 |
| `docs/service-ipc-preprint.md:4/26/28` | 「当前代码中**不存在**任何服务进程、命名管道或凭据接口」「复用 transport/framing」「服务**不**代为注入输入」 | 三条全部与实现相反（`protocol.hpp:3-6` 明说不用四字节长度前缀；`inject_win.cpp:252-284` 就是服务代为解锁注入）。按这份稿做威胁建模会得到"服务不碰桌面"的错误结论，而它唯一真的没实现的那条（T-2 管道抢占）恰好是最严重的 |

这三条按 CREW.md 的口径（「注释与实现反向，比没有注释更贵」）算 P2 缺陷，不是"文档待补"：
每一条都已经被或即将被用来指导一次改动。修法与验证：改文字，并让 §7 第三批的解锁服务改造
在改完之后重跑 README 那条 `serve --console` 流程，输出必须与文档逐字一致。

### 未证实（不主张，只记录）

- **`CloseHandle` 关 legacy DXGI 共享句柄**（`render_win.cpp:387`、`:703`）：按 MSDN 这些句柄
  不应由调用方关闭。我没有真机复现，不主张它是缺陷；但它与"句柄值可能被复用"叠加时是
  §2 那条 bridge race 的放大器。
- **`sc.exe` 存储的 binPath 无引号**（CWE-428）：需要一台已装服务的机器跑 `sc qc` 才能确认。
- **`pipe_win.cpp:290/312` 在 `FILE_FLAG_OVERLAPPED` 句柄上同步读写**：团队现场验过注入链路，
  实测能跑，不列为缺陷。
- **DPMS 关屏后 Linux 抓到的是黑帧还是最后一帧**：取决于 X server 与驱动，未实测。若确实是黑帧，
  它会被判黑并触发 `black_exhausted`，症状与真实故障完全一样。
- **30 位深屏的 `bits_per_pixel` 是否仍为 32**：§4 那条 P1 的推断基于 X11 的 10-bit 约定，
  未在真机验证。
- **`XInitThreads` 全仓零调用**，而 `media_engine_linux.cpp:41-42` 的注释假定"两条连接让抓帧线程
  与注入线程互不阻塞"：今天 `RunHost` 单循环，不可达；一旦有人把注入挪到独立线程就是未定义行为。
- **长稳 30min host RSS 漂移 5.64% 判据未裁定**：本次不碰，属于已知未解。

---

## 7. 分批实施计划

原则：每一批都能独立合并、独立回滚；每批都必须带一条**能红**的验证；先止血再结构。
不引入新开关、不新增第三方库、不改协议、不改门禁阈值。

### 第一批（止血，约 1 天）—— 目标：把"用户直接撞上的错"变成明确错误

| # | 条目 | 位置 | 量 |
|---|---|---|---|
| 1 | 右键/中键按 `event.buttons` 分派 | `session_shell_page.dart:1863-1888` | S |
| 2 | `SetError` 自锁：两处调用点改成裸 `return`，加 ctest | `nycdesk_ffi.cpp:389-391`、`:685-687` | S |
| 3 | 会话生命周期事件接线（kind 3/4 → 活值） | `desktop_native.dart:310`、`ffi_pairing_gateway.dart:207` | M |
| 4 | `_live` 改 `copyWith`（保住 `selectedDisplayId`/`displays`） | `ffi_pairing_gateway.dart:585-590` | S |
| 5 | 屏表读取上限夹到 `total` | `ffi.dart:1192-1197` | S |
| 6 | 设备丢失判据：`Present` 返回前判 `GetDeviceRemovedReason` | `render_win.cpp:165-168` | S |
| 7 | 纹理桥注销先置 `expired` | `native_texture_bridge.cpp:86-89` | S |

这七条互不重叠，改动量都在十行以内，其中 1、2、4、5、7 是"删掉一段错代码"而不是加机制。
判据：5 条 ctest + 3 条 widget/单元测试，全部现在红、修完绿。

### 第二批（结构，约 2 天）—— 目标：把"失败"从静默变成可处理

1. 设备重建入口（§2 P1 的第 (2) 步）+ `FRAME_FAILED` 在 Linux 上的映射（§2 P2）。
2. 编码器输出 sample 记账（§3 P1）、摄像头运行期失败上报（§3 P1）。
3. `ReleaseTexture` 拆锁（§1 P1）、`state->input` 换 `shared_ptr`（§1 P1）。
4. Linux：evdev 补 11 键 + 门禁补反向一半（§4 P1）、`input_authorization` 如实（§4 P1）、
   文本注入的卡键（§4 P1）、CPU 渲染器就地写（§4 P1）。
5. `capture_wgc` / `capture_gdi` / `session_wakelock` / `local_input_win` /
   `session_control_win` / `tls_schannel_server_core` 那批资源项（§3 表）。
6. 文件传输三个动作的返回码（§5 P1）、接管态的 controlling 判定（§5 P1）。

### 第三批（安全与长尾，约 2-3 天）

1. **解锁服务的安装目录与 DACL（§3 P0）——单独评审**：它改变用户机器上的安装形态，
   要在真机（`.7`/`.217` 之前先在一台可弃机器）走一次 install/upgrade/uninstall 全流程。
2. 管道口令加密（AEAD）+ 管道服务端身份校验（§3 P0）。
3. Reliable 车道背压二选一（§4 P1）：加限制，或把注释改成事实并加统计。
4. 共享纹理双缓冲（§2 P1），或只落地"如实口径"的文档改写。
5. 显示器排序编号收进 common（§4 P2 表第一行）——纯逻辑，收进去之后两台被控端的 id 才真的稳定。

### 不做

- 不给 `State::mutex` 加 `recursive`（会把所有同类误用变成静默成功）。
- 不在 `Present` 里自旋重建设备（会与引擎纹理注册打架）。
- 不给共享纹理加 `SHARED_KEYEDMUTEX`（ANGLE 不会 `AcquireSync`，加了直接死锁）。
- 不改 `dup` 阈值、不改门禁断言来给本批让路。第一批全是删减和十行内改动，dup 不会上涨。

---

## 8. 本批实测记录（可复现）

1. **自锁的两平台行为**：15 行独立探针（`lockprobe.cpp`，非产品代码），同一 `std::lock_guard`
   套 `std::lock_guard<mutex>`：
   - `g++ 16 (winpthreads)`：`outer locked` 之后 8s 超时未打印（EXIT=124）。
   - `cl 19.44 /std:c++17`：`outer locked` → `inner threw exception`（EXITCODE=0）。
2. **对出货 DLL 的实际返回**（`LoadLibrary` 加载 `build/win_media/nycdesk_ffi.dll`，
   `listen_auth` 起会话后调 `connect_persistent_tls`）：

```
listen_auth rc=0
before: last_error_code=0 session_running=1
connect rc=-6  last_error_code=-6  last_error='连接参数处理异常'  session_running=1
```

   契约（`docs/desktop-ffi-v1.md` §4）要求的 `-9 (ALREADY_RUNNING)` 从未出现。
   探针与二进制留在 `~/.capy/work/review-platform/`，未进仓库、未进提交。
3. **未跑构建**：本次是只读审查，没有编译任何目标，也没有跑 `ctest` / `flutter test`；
   §7 里每条「验证」都是判据设计，不是执行结果。第一批开工后应由实施线程逐条跑红再修。
