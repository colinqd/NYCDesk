# NYCDesk 五份接口契约索引（P0/P1 冻结）

> 依据 `DOC/NYCDesk-评审结论与最终方案-v1.1.md` §3.3：**五份契约，P0/P1 冻结**。每份契约必须含
> schema / 版本 / 错误码 / 契约测试；**跨契约直读对方内部状态 = 违规**。
> 本文是索引与判定规则，具体 schema 以「事实源」列为唯一权威。

## 1. 契约总表

| # | 契约 | 事实源（唯一权威） | 生成物 / 实现 | 消费方 | 版本 | 错误码 | 契约测试 |
|---|---|---|---|---|---|---|---|
| ① | **Flutter ↔ 原生帧/输入/控制**（IPC） | `docs/contracts.md` 本章 + `native/common/include/nycdesk/media/interfaces.hpp`（C++ 侧冻结签名） | C++：`MediaEngine`/`CaptureBackend`/`InputBackend` + `CreateMediaEngine()`；Dart：`apps/desktop_ui/lib/`（P1 落地 Dart 侧 stub） | Dart UI ↔ Win/Linux/Android 媒体引擎 | IPC-v1（P1 实现通道，P0 只冻结签名） | `errors.toml` 全部 + `Status`（C++，见 `nycdesk/common/status.hpp`） | `tests/native/`（C++ 接口面）+ P1 的 IPC 端到端测试 |
| ② | **控制协议 v2**（会话消息 11 条） | `protocol/schema/protocol.toml` 的 `[session.*]` | Go `messages_gen.go` / C++ `protocol_gen.hpp` / Dart `messages_gen.dart` | 三端客户端 + 契约测试 | `protocol_version=2`, `schema_rev=3` | `errors.toml`（17 条） | `tools/ci/contract_check.py`（符号数/manifest 哈希）+ `gen.py --check` |
| ③ | **媒体包格式**（20 字节包头 + 分片） | `protocol/schema/protocol.toml` 的 `[media.header]` + `[constants]` | C++ `MediaHeader` + `PackMediaHeader`/`UnpackMediaHeader`；Go `MediaHeader` + `Pack/UnpackMediaHeader`；Dart `MediaHeader` | Win/Linux/Android 媒体引擎 ↔ 传输层 | `schema_rev=3`，包头 20B 小端 | `errors.toml` 中的 `CODEC_UNSUPPORTED`/`NETWORK_UNREACHABLE`/`RELAY_REQUIRED` | `static_assert(sizeof(MediaHeader)==kMediaHeaderSize)`（编译期）+ `tests/native/protocol_header_test.cpp`（pack/unpack 往返） |
| ④ | **信令消息**（7 条） | `protocol/schema/protocol.toml` 的 `[signaling.*]` | Go `messages_gen.go`（`Signaling*` 前缀）+ C++/Dart 同名类型 | 信令服务器 ↔ 三端客户端 | `schema_rev=1` | `errors.toml` + 新增 `PAIR_CODE_INVALID`/`PAIR_CODE_EXPIRED`/`RATE_LIMITED`/`VERSION_UNSUPPORTED` | `tools/ci/contract_check.py` + Stage B `internal/registry` 单测 |
| ⑤ | **服务 IPC**（G-Service，P2/P3） | 待定（P2 设计评审后补，**外部安全评审签收**） | Windows 服务 / 凭据提供程序 ↔ 客户端 | 客户端 ↔ 特权服务 | IPC-v0（P3 硬化） | `errors.toml`（`AUTH_FAILED`/`INTERNAL` 等） | P3 安全评审用例集（本阶段仅占位） |

### 契约 ⑤ 的当前状态

Stage A **只占位不实现**：本机无 MSVC/Windows SDK、无服务调试环境，且远程解锁属 P2 最小链路 + P3 硬化，
**外部安全评审通过是 v1.0 发布硬门槛**（不可降级）。任何人不得在 P2 前凭猜测写死 IPC 结构。

## 2. 跨契约红线（任一即违规，CI/评审拦截）

1. 平台层（`native/win_media`、`native/linux_media`、`apps/android/android`）**不得**绕过 `MediaEngine`/`CaptureBackend`/`InputBackend` 直接读会话状态或协议结构。
2. Dart 侧**不得**读 `MediaEngine` 内部状态（只能走契约 ① 的消息），也**不得**手写任何 `protocol.toml` 的镜像结构体。
3. 传输层**不得**解析控制协议语义（只搬字节）；反之控制层**不得**依赖传输实现的类型。
4. 信令消息与控制消息**共享同一份 `MsgID` 空间与同一套错误码**；不允许信令侧另定义 `ErrorCode`。
5. 任何契约变更必须先改 `protocol/schema/*.toml` 或 `interfaces.hpp`，再重新生成 + 跑契约测试；**改动生成物 = 违约**。

## 3. 层级归属规则（判据表）

| 判定问题 | 答案落点 |
|---|---|
| 这段代码只调 OS API 吗？ | 是 → platform 层（`native/win_media` / `native/linux_media` / android） |
| 这段代码与 OS 无关、且两端都要用吗？ | 是 → `native/common`（C++）或 Dart 共享层 |
| 这段代码只在 Go 信令服务器跑吗？ | 是 → `server/signaling/internal/`（薄壳不得含判断） |
| 这是消息结构体 / 错误码 / 常量 / profile 参数吗？ | 是 → **只能是生成物**，源在 `protocol/` |
| 这是 CAD 与 Office 的差异吗？ | 是 → **配置数据**（`protocol/profiles.toml`），禁止代码分支 |
| 这段是 UI 吗？ | 是 → `apps/desktop_ui/lib/`，且**任何帧不得经过 Flutter 图像管线** |

自动检查（`python tools/ci/runall.py`）：

- `dupcheck.py`：token 级复制检测，重复体积占比 > 3% → 失败（生成物与违规夹具按 `rules.toml` 排除）。
- `boundary_check.py`：规则 ① 平台目录互引；② 平台目录引用业务逻辑头（`black_frame.hpp`/`capture_ladder.hpp`/`session_state.hpp`/`frame_assembler.hpp`/`display_map.hpp`）；
  ③ 平台目录出现 `if (cad|office)` 类 profile 分支或 JSON 字样；④ 各平台目录 LOC ≤ 15000。
- `contract_check.py`：`gen.py --check` 零漂移 + `manifest.json` 哈希 + 生成物符号数 = schema 消息数 + `Code generated` 头。
- `semantic_sync.py`：桌面 Dart 与 Android Kotlin 之间**手写的同语义镜像**（配对码限制、连接状态词、能力表、内置端点、profile 缺省值、协议常量……）按 `tools/ci/semantic_pairs.toml` 显式配对逐**值**比对；配对表之外不许靠名字猜，符号被改名/删除判缺失。
- `metrics.py`：复用率（common + Dart 共享 + Go core）≥ 60%，平台 LOC ≤ 15000。

## 4. 输入编码约定（契约 ① 的实现约定，P0 定稿）

`InputBackend::Key(ScanCode code, bool down, Modifiers modifiers)` 的 `code` 是平台无关的
**PC 扫描码（set 1）**，不是虚拟键码、不是 UTF-16 字符。这条约定不写清楚，下一个平台实现
（Linux/Android）必然会各写一套，然后「同一个键在 Windows 上是 A、在 Linux 上是别的东西」。

| 位 | 含义 |
|---|---|
| `0x00FF`（低字节） | set 1 扫描码（`0x01`..`0x7F` 常见范围，`0x00` 非法 → `InvalidArgument`） |
| `0x0100` | E0 前缀扩展位：置位表示该键需要 `KEYEVENTF_EXTENDEDKEY`（Linux 侧对应 `EV_KEY` 的扩展码） |
| 其余位 | 保留，必须为 0（平台实现可以忽略，但注入方不得使用） |

三个例子：

| 键 | `ScanCode` | 说明 |
|---|---|---|
| `A` | `0x001E` | set-1 扫描码 `0x1E`，非扩展键 |
| 左方向键 | `0x014B` | `0x4B` + E0 扩展位（Windows 上等价 `VK_LEFT`，但没有 VK 也照样能注入） |
| 小键盘回车 | `0x011C` | `0x1C` + E0 扩展位（与主键盘回车 `0x001C` 是**不同**的键，这正是扫描码必须带扩展位的原因） |

> ⚠ **`0xE04B` 是错误写法，实现必须拒收**（本轮发现的口径错误，团队裁决 C 定稿：保留 bit 0x0100，
> 不翻转成「E0 当高字节」）。E0 是 PS/2 流里的**前缀字节**，本约定把它折叠成 `bit8` 这一个标志位，
> 所以左方向键是 `0x4B | 0x0100 = 0x014B`。`0xE04B` 是「把 E0 当成高字节」的另一种记法，两者**不等价**
> —— 之前本节表格写 `bit 0x0100`、例子却写 `0xE04B`，而 `input_win.cpp` 按 `bit 0x0100` 实现，
> 于是照例子发 `0xE04B` 会被静默注入成小键盘 `4`。
> 现在统一按「低字节 = 扫描码、bit8 = E0 标志」：例子、实现、契约三处一致。
>
> 实现要求（可执行形式见 `native/common/include/nycdesk/media/scancode.hpp` 的 `IsValidScanCode`）：
> **高字节只允许 `0x00` / `0x01`，其余一律返回 `InvalidArgument`**。
> `0xE04B`、`0xE11C`、`0x024B` 必须被拒收，`0x014B` 必须被识别为 extended —— 宁可拒收，
> 也不要静默注入一个错的键（错键比不按键更难排查）。

为什么用扫描码而不是虚拟键码：VK 在 AltGr / IME / 布局切换（例如 Dvorak、法语 AZERTY）时语义会变，
而远端看到的应该是「物理按下的是哪个键」—— 这与本机用户看到的一致；扫描码是物理键位，语义稳定。

**三端一致性由门禁兜底（P2-K5，2026-11-26）**：三端各有一张表——桌面 Dart
`apps/desktop_ui/lib/src/session/scan_code_map.dart`、Android Kotlin
`apps/android/app/src/main/java/com/nycdesk/app/input/ScanCodes.kt`、被控 C++
`native/common/src/input/keymap.cpp`（VK 兼容表）与 `native/linux_media/keymap_evdev.cpp`（evdev 表）。
四张表共用一份期望值 `tests/fixtures/keymap/scancode_contract.json`（102 条键位），
由门禁 `tools/ci/check_scancodes.py`（`runall.py` 的一道）逐端核对，且**双向**卡覆盖率：
表里有、fixture 没登记的键同样判红。改扫描码的顺序是先改 fixture、再改三端实现。

修饰键不走 `code`：`Modifiers{ctrl,shift,alt,meta}` 描述的是**这次按键事件发生时的修饰键状态**，
平台层负责把它同步成真实按下状态，并且**只能抬起自己按下的修饰键**（用户手按着 Ctrl 时，
远端一个无修饰键的事件不能把本地 Ctrl 强制抬起）。实现见 `native/win_media/input_win.cpp`，
真机验证见 `reports/stage-c-gcad0-local.md` §6.7。

**多屏的三条约定（schema_rev 6 / 10）**：

1. **主屏判定 = 虚拟桌面原点 (0,0)**。wire 上的 `Display` 没有 `primary` 字段，是三端共同的
   约定而不是遗漏：Windows 上主屏的 `rcMonitor` 恒从 (0,0) 起，所以 (x,y) == (0,0) ⟺ 主屏。
   加一个 `primary` 位要多改三处判定逻辑，为一个便利引入三处不一致风险，不做。
2. **`display_id` 的 0 是「主屏」别名**，与表中主屏那项的真实 id 等价（host 分配的 id 从 1 起）。
   主控端送 0 永远合法；送其他值必须能在屏表里找到，否则就是错位。
3. **屏表走两条通道**：`signaling.register`（rev 6，经 lookup 的主控端可见）与
   `session.start.displays`（rev 10，直连的主控端也可见）。两条通道是**同一份数据**、同一个
   拼装点（`native/common/src/display_wire.cpp`），不是两份口径。只改一处会立刻被
   「桌面壳看不到屏表」这类问题咬住。
### 4.1 长按重复由主控端补发（R-05）

被控端收到的每一条按键都是 `SendInput` 注入的**一次** KEYDOWN，注入路径里没有键盘驱动的
重复定时器（`WinInput::Key` 每次调用只发一条 `INPUT`）。所以「按住方向键连滚」不能指望被控端
自己重复，必须由主控端按固定节奏补发按下事件。

节奏用两个常量（`apps/desktop_ui/lib/src/session/key_repeat.dart`）：

| 常量 | 值 | 含义 |
|---|---|---|
| `kKeyRepeatInitialDelay` | 500 ms | 按下后多久开始连发（与 Windows 默认重复延迟一致） |
| `kKeyRepeatInterval` | 33 ms | 连发间隔（约 30 次/秒，等于 Windows 最快重复率） |

两条口径：

1. **系统报的重复不转发**。Flutter 把系统自动重复报成 `KeyRepeatEvent`，它和本地补发叠加会
   让远端看到两套节奏，所以 `KeyRepeatEvent` 一律丢弃，只认本地补发的定时器。
2. **修饰键不补发**。按住 Ctrl 不需要连发，只有普通键排重复。

> 待验证项（不阻塞实现）：Windows 是否会对 `SendInput` 注入的 KEYDOWN 生成重复消息。
> 若会，远端会同时看到「本机补发 + 系统重复」两套节奏，届时把 `kKeyRepeatInterval` 调大
> 或改为不补发即可——这正是把节奏做成本地常量、而不是依赖系统行为的原因。

### 4.1.1 哪些输入帧携带「绝对落点」（2026-11-28 定稿）

`session.input` 的 `x_norm` / `y_norm`（0..10000）是**唯一**的绝对坐标字段，`x` / `y` 是
DEPRECATED 兼容位（恒 0，任何实现都不得据此定位）。但**不是每一帧的 `x_norm` 都会被用于定位**：

| kind | `x_norm`/`y_norm` 的作用 | 依据 |
|---|---|---|
| `MouseMove` 且 `dx==0 && dy==0` | **绝对定位**：把远端光标移到该点 | `native/common/src/input/input_pipeline.cpp:251-255`（`DeliverPendingMove` 只认 `x_norm/y_norm`） |
| `MouseMove` 且 `dx`/`dy` 非 0 | 相对位移，坐标字段忽略 | 同上 `:245-250` |
| `MouseButton` / `MouseWheel` / `Key` / `ReleaseAll` | **不参与定位**：只把挂起的 `MouseMove` 落地，然后在光标当前处动作 | 同上 `:113-126`（注释写明「MouseButton 帧自带的 x_norm/y_norm 不参与定位」） |

为什么按钮帧不定位：真机反馈过「触摸板上点一下，光标先跳到别处再按」。触摸板语义下，
手指位置与远端光标位置无关，按钮帧里的坐标只能是「光标在哪」的复述，复述不该变成移动指令。
生产者（Android 主控、本机采集、FFI）仍然必须**填**这个字段——它是 schema 的 required 位——
但填的值只用于诊断，不表达意图。

推论（落地要求）：**想让点击落在某一点，必须先发一条绝对 `MouseMove`，再发 `MouseButton`。**

实测反例（2026-11-28，真机 + 低级鼠标钩子取证）：App 侧 `x_norm=8333` 的点击序列是
`MouseMove(8333,1708)` → `MouseButton(…)`，宿主注入落在 `(1599,184)`（= 0.8333×1920,
0.1708×1080）；而当**同一个点连点两次**时，客户端因为「落点没变」省略了那条 `MouseMove`，
于是第二次点击落在当前物理光标处（实测 `(1213,635)`，当时人手在动鼠标）。
也就是说：坐标映射本身是对的，漏的是「每次点击都要重新声明落点」这条前提。
主控端实现必须保证点击前**总是**先发绝对 `MouseMove`（不要按「落点是否变化」去省略），
否则人手一动鼠标，下一次点击就落在人手那一点——表现是「点了没落在我点的地方」。

### 4.1.2 `session.text` 的 `replace_len` 由被控端**执行**（2026-11-30 定稿）

`session.text.replace_len` 不是提示位，是被控端必须执行的删除量：接收方先从**本会话已注入的
文本尾部**删掉这么多 UTF-16 码元，再注入 `text`。由此得出四条可执行约定：

1. **`text` 为空 + `replace_len>0` 是纯删除**，不得按「空串 = 无操作」早退。主控端把输入法
   落点里的内容删掉时发的就是这一条（`apps/desktop_ui/lib/src/session/ime_text_forwarder.dart`
   的差分只对文本通道的字符用 `replace_len`，ASCII 走按键通道、退格由客户端自己发）。
2. **删除量的证据只能来自被控端自己的记录**：它记的是「本会话通过文本通道注入了哪些字符、
   每个字符占几个码元」，退格次数按**字符**算，不按码元算（一个 emoji 是 2 个码元、1 次退格）。
   实现见 `native/common/src/input/input_pipeline.cpp` 的 `NoteInjectedText` / `DeleteInjectedTail`。
3. **记录里没有的部分不许猜**：`replace_len` 超出已注入文本（那段是走按键通道打的，或上一个
   会话留下的），只删能对上的部分并打一行日志，**不补猜测性退格**——按一次退格就是删用户正文，
   而这里的证据不足以判断该不该删。会话结束（`ReleaseAll`）时记录清空。

4. **同一个物理键不许在两条通道上各来一遍。** Windows 上一次按键既有 `WM_KEYDOWN`（主控端转成
   `session.input` 的扫描码）也有 `WM_CHAR`（落进主控端输入法落点，变成一个字符）。两条都送，
   远端就是「`aa`」。所以上屏文本带 `covered_key` = 产生这个字符的物理键扫描码（0 = 不是按键
   产生的），**由被控端去重**：本会话里这个扫描码注入成功过就丢掉这段文本。判据必须是这一个
   事实，**不许**掺时间窗口或「最近一条」——真实链路里 Key 帧与上屏文本之间没有上界（背压、
   重连、宿主侧重试都会把它推到几百毫秒之后），而中间夹了别的按键时「最近一条」也对不上；
   两种掺法都只剩一个结果：远端多一个字符。判据留在被控端 —— 只有它知道那条 Key 帧到底注入
   成功没有；客户端按帧边界猜，漏判就是远端多一个字符（用户报的「莫名其妙多一个 a」），
   误判就是把用户真要的字吞掉。客户端在 ABI 不支持该字段时会退回「自己丢副本」，两条路都
   不会让同一个字符出现两次。
5. **跨通道的顺序由发送端保证**：输入队列没排空（队首因 Busy 没有发出去）时，文本帧一条都不许
   发。被控端手里的 `covered_key` 是补丁，顺序才是根 —— 让文本越过按键帧，等于把「先上屏后落键」
   这个本该不可能出现的时序送进对端（见 `InputInjector::TextMayProceed`）。
为什么这几条要写进契约：忽略 `replace_len` 时，主控端每一次删除都在远端静默丢失，本地却以为
发成功了（差分基准照常推进）。用户看到的是「远端凭空多出一个字符」——典型是输入法回改后
残留的那个拼音字母——而两端的日志、计数、`text_rx` 全都正常。这类故障只能靠契约 + 单测钉住。
### 4.2 光标夹取（M4 鼠标锁定）的坐标口径与生命周期

锁定态是两条腿，缺一条都不成立：只发相对位移不夹取，光标会跑到别的窗口上、点击落在别人身上
（远程接管场景下这是安全问题，不是手感问题）；只夹取不发相对位移，光标被夹在窗口里却仍按
绝对坐标映射，远端指针会跟着本地指针一起被窗口边界截断。

| 项 | 口径 | 为什么 |
|---|---|---|
| 矩形坐标系 | **客户端物理像素**（窗口内容区左上角为原点），右/下开区间 | Dart 只知道视频区在窗口内的位置：Flutter 不暴露窗口在屏幕上的原点，pubspec 里也没有 `window_manager` 这类依赖。屏幕矩形必须由持有 HWND 的 runner 换算 |
| 谁算矩形 | Dart（视频区内容矩形 × devicePixelRatio），runner 只做一次 `ClientToScreen` | 「锁哪一块」是 UI 策略（§3 层级归属）；让 native 去猜窗口（枚举本进程窗口 / 取前台窗口）在远程接管场景下就是安全缺口 |
| 夹取实现 | `windows/runner/CursorClipBridge`（`nycdesk/cursor_clip` 通道，Win32 `ClipCursor`） | ClipCursor 只有一份实现；runner 天然知道窗口移动/失焦/销毁，清除路径不必跨进程补 |
| 相对位移来源 | Raw Input 的 `llLastX/llLastY`（`WM_INPUT`）→ FFI `nycdesk_input_forward_relative` 直送 `session.input` | 夹取只约束光标位置，不改变 Raw Input 的增量；直送不经过 Dart（`NycdeskInputEvent` 指针只在回调期间有效） |
| 失败语义 | 夹取被系统拒绝（切桌面/UAC/无前台窗口）→ 返回 false，UI **不进入**锁定态 | 「显示已锁定、光标却能跑出窗口」比不锁更危险 |
| 必须清除的路径 | Esc、解锁按钮、组件 dispose、会话结束、应用失焦（生命周期回调）、前台看门狗（500ms）、窗口失焦 `WM_ACTIVATE`、窗口销毁、进程退出 | Win32 不会在失焦/切桌面时自动解除夹取；漏一次用户就看见「鼠标被关在矩形里」 |
| 藏不藏本地光标 | **只当被控端真的把光标画进了帧才藏**（`session.start.cursor_baked` → `CaptureBackend::cursor_baked()` → `NycdeskFrameStatus.cursor_baked`，schema_rev 7） | 画面里没有光标时把本地的藏掉，用户一个光标都看不见——这是 `M4` 的安全前提，不是体验问题。WGC 设了 `IsCursorCaptureEnabled` 才是 true；DXGI/GDI 恒 false；老对端不发 = false = 不藏（失败安全） |

另外三条实现约定：

1. **锁定期间 raw sink 的键盘事件一律丢弃**（native 侧丢）。键盘走 Flutter 的
   `KeyboardForwarder`（修饰键跟踪、失焦补 up、R-05 长按补发），两条通道都发就是双份按键。
2. **锁定期间不发绝对位移**。绝对坐标在到达夹取边界后就停了，而 Raw Input 仍报真实增量，
   两条通道并存会让远端看到「一边被拽回、一边往前跑」的抖动。按键与滚轮仍走 Flutter 指针路径
   （它们没有坐标语义，远端在自己的光标位置点击正是期望行为）。
3. **窗口移动/缩放/换 DPI 后重新夹取**。夹取矩形是绝对屏幕坐标，窗口一动旧矩形就落在错误位置；
   runner 记的是**客户端矩形**，所以它自己就能在 `WM_MOVE/WM_SIZE/WM_DPICHANGED` 上重算。

## 5. 契约 v2 候选（P0 不加，先登记）

Stage C 真机实现暴露了两个缺口。两者都**不阻塞 P0**（有可用旁路），但都属于「早晚要还」的债：
改它们要联动 Dart FFI + 两个平台实现，必须在 P0 冻结期之外单独立项。

| 候选 | 缺口 | 现状（P0 旁路） | 为什么现在不加 |
|---|---|---|---|
| `CaptureRequest.target_window` | `CaptureLevel::WgcWindow` 无法通过公共接口指定目标窗口（`CaptureRequest` 只有 `display_id`） | `native/win_media/win_probe_hooks.hpp` 的 `SetWgcWindowTarget*`（**仅探针/集成测试**，产品路径不得调用） | 加字段要同步 Dart FFI 与 Linux/Android 两个实现；P1 的「窗口选择」交互还没设计，字段形态（HWND？跨平台 id？）现在定就是猜 |
| `CaptureBackend::last_status_detail()` | 只能拿到 7 个值的 `Status`，拿不到原始 `HRESULT`/errno；`NotSupported` 这一层抽象分不清「跨适配器」「锁定会话」「HDR 格式」 | `win::LastCaptureStage()/LastCaptureHresult()`（进程级单槽，仅探针） | 错误详情格式（字符串？结构体？）会渗进日志与 UI，需要先定观测口径；且平台层不得为此引入字符串分配（热路径） |

同类待办（已知但优先级更低）：`MediaEngine` 没有「编码器能力/关键帧」的真正实现前，
`QueryCaps()` 与 `RequestKeyframe()` 只能如实返回 `false` / `NotSupported`（见
`native/win_media/README.md` 的「诚实边界」）。

## 6. 门禁判据（含绝对值）

`python tools/ci/runall.py` 编排全部门禁（**清单与顺序以 `runall.py` 的 `GATES` 为准，跑 `--help` 即见**；
道数与实测值不在这里抄，看 [`DOC/STATUS.md`](../DOC/STATUS.md) §2）。
除 `metrics` 外都是**阻断门禁**（任一 FAIL → exit 1）；`metrics` 出指标并在复用率不足时 FAIL。
`scancode` 是 P2-K5 新增的三端扫描码表一致性门禁（`tools/ci/check_scancodes.py`），判据见 §4。
下表的阈值都在 `tools/ci/rules.toml`，改阈值必须同时改本节并说明理由。

| # | 判据 | 可执行实现 | 现状值 | 阈值 / 上限 | 判红条件 | 反向夹具（`--selftest`） |
|---|---|---|---|---|---|---|
| 1 | **required 结构体字段**必须真实存在 | `contract_check.py::check_required_struct_fields` | 1 个（`signaling.lookup_reply.device`） | 生成物校验路径 ≥1 端引用 **且** `tests/contract/fixtures/<msg>.json` 含该 wire 名 | 生成物三端都不引用，或 fixture 缺该键 | `required_missing.json` |
| 2 | **绝对重复 token**（防「加代码稀释分母」） | `dupcheck.py`（`[dup] abs_cap`） | 见 [`DOC/STATUS.md`](../DOC/STATUS.md) §2 | `abs_cap = max(5700, round(0.015 × 当次总 token))`（随规模推导，不写死） | `dup_tokens > abs_cap` | `dup_block_a/b.cpp`、`dup_cap_proportional_*` |
| 3 | **日志泄漏**（敏感标识符不得进日志） | `secret_leak_check.py`（`[secret]`） | 0 泄漏（扫描文件数见 §2） | 0 泄漏 | 同一日志语句出现 `pairing/proof/psk/password/token/secret/pin` 标识符 | `secret_in_log.cpp` |
| 4 | **schema_rev 上限** | `contract_check.py::check_schema_rev_cap`（`[contract].schema_rev_max`） | 当前 `schema_rev` 见 §2 | `[contract].schema_rev_max`（随 schema 抬升） | `schema_rev > schema_rev_max`（或 `--schema-rev` 传入超限值） | `--schema-rev 8` 直接判红 |
| 5 | **v2 字段防偷跑** | `contract_check.py::check_v2_guard`（`V2_FIELD_MIN_SCHEMA_REV`） | 仅 `scancode_extended_bit`（rev≥2 已冻结） | 登记字段的最低 rev | 字段出现但 `schema_rev` 低于登记值 | `v2_field_early.hpp` |

### 6.1 required 的语义边界（为什么只断言「≥1 端 + fixture」）

`FieldSpec.required` 此前**只解析不断言**。P1-11 起改为可证伪断言，但如实说明当前能力：

- 标量 / `list` / `enum` 的必填由生成物的 `Validate`/`ToJson`/`Decode` 覆盖（既有行为）；
- **结构体**必填目前只有 C++ `Decode<Msg>Ex` 生成了 null 校验；Go / Dart 生成器尚未生成
  「结构体字段不能为空」的运行时校验，运行时兜底在 fixture + e2e。
  因此门禁要求「三端中至少一端引用该字段」**且**「fixture 真的带这个键」，
  详情里逐语言打印 `cpp=✓ go=✗ dart=✗`，不假装三端都校验了。
- 要升级成「三端都必须引用」，先让生成器补齐结构体必填校验，再把 `check_required_struct_fields`
  的 `any(langs.values())` 收紧为 `all(...)`——这是**生成器变更**，必须先升 `schema_rev`。

### 6.2 绝对值的由来

- 比值型门禁（`ratio > 3%`）可以被「往仓库里加不重复代码」稀释，所以必须叠加绝对上限；
- 绝对上限的历史：`4000`（P1-1 基线 2714 ×1.47）→ `5500`（W5 收口，依据见 `coord/status.md §50`）
  → `5700`（2026-11-26 阶段 0 门禁三修后实测 5506 + 4.4%）；
- **2026-11-26 起改为随规模推导**：`abs_cap = max(5700, round(0.015 × 当次总 token))`
  （`[dup] abs_floor_tokens` / `abs_cap_ratio`，显式配 `abs_cap` 时以后者为准）。
  理由：固定常数作用在增长的量上，迟早会因为「代码变多」而误报，与「重复占比是否健康」脱钩；
  地板 5700 保留 ratchet 语义，只允许随代码量放大，不允许随时间自动放宽。
- 当期实测：**5649 / 390926（1.45%）**，cap = 5864（1.5% 生效，非地板），余量 215；
- 分母只统计源码：`exclude_globs` 排除构建产物（`apps/*/build/**`、`**/CMakeFiles/**`、`**/cmake-build-*/**` 等），
  否则同一份代码会因为「本机是否构建过桌面」给出不同分母（实测 395302 与 390926 两种）；
- 抬阈值仍必须附当期基线与理由（`ratio_max` 3% 不动）；重复块真正消除后自然回落。

### 6.3 日志泄漏的判定口径

- 扫描 `*.cpp / *.hpp / *.go / *.dart`（`[secret].scan_roots`），先抹掉注释与字符串内容，
  行号保持不变；
- 日志调用形态：`log/LOG…(`、`print/printf/Printf(`、`fmt.Print…`、`std::cout|std::cerr`、
  `OutputDebugString…`；跨行 `<<` 链与 `printf` 参数列表按**同一条语句**判定；
- 函数定义头（`void LogProof(const std::string& proof) {`）不算日志调用，避免把
  「函数名带 Log、参数名带 proof」误报成泄漏；
- 排除规则刻意收窄：只排除 `tests/fixtures/**`（故意违规的夹具）与 `**/README*`。

## 7. v2 状态（proposal / 冻结）

### 7.1 已冻结（v1，schema_rev = 2）

| 项 | 落地版本 | 说明 |
|---|---|---|
| 会话 10 条 + 信令 12 条消息（共 22 条）/ 94 字段 | rev 1 | 事实源 `protocol/schema/protocol.toml` |
| `scancode_extended_bit`（`0x0100`） | rev 2（P1-2） | 见 §4：E0 折叠为 bit8，`0xE04B` 必须拒收；三端生成物与 `media/interfaces.hpp` 已同步 |
| 13 条错误码、常量、枚举 | rev 1–2 | `errors.toml` / `protocol.toml [constants]` |

冻结的含义：生成物里的名字、字段顺序、类型、`MsgID` 数值不得手改；任何变更必须
改 schema → `python protocol/codegen/gen.py` → 跑 `contract_check.py`。手工改生成物会让
`contract` 门禁判红（夹具 `contract_tampered.hpp` 即此场景）。

### 7.2 提案（v2-P2，未立项，**禁止偷跑**）

| 候选 | 登记最低 rev | 现状 | 为什么还是 proposal |
|---|---|---|---|
| `CaptureRequest.target_window` | 3 | 无字段；窗口目标仅探针钩子 `SetWgcWindowTarget*` | 跨平台 id 形态（HWND？句柄表？）未定，需要联动 Dart FFI 与 Linux/Android |
| `CaptureBackend::last_status_detail()` | 3 | 无方法；错误详情靠 `LastCaptureStage()/LastCaptureHresult()` 探针 | 字符串/结构体形态未定，且热路径不允许字符串分配 |
| 结构体必填的三端运行时校验 | 3 | 仅 C++ 生成；Go/Dart 靠 fixture + e2e | 属于生成器行为变更，必须先升 `schema_rev` 再改生成物 |

`target_window` / `last_status_detail` 在 `schema_rev=2` 下**不允许出现在 `protocol.toml`
或任何生成物里**。`contract_check.py::check_v2_guard` 的登记表
`V2_FIELD_MIN_SCHEMA_REV` 会在「字段出现但版本不足」时判红（夹具 `v2_field_early.hpp`）。
要正式落地 v2 字段，顺序是：评审通过 → 升 `schema_rev` 与 `[contract].schema_rev_max`
→ 改生成器 → 重新生成 → 更新本节。跳过任何一步都会被门禁拦下。
