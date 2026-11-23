# NYCDesk 五份接口契约索引（P0/P1 冻结）

> 依据 `DOC/NYCDesk-评审结论与最终方案-v1.1.md` §3.3：**五份契约，P0/P1 冻结**。每份契约必须含
> schema / 版本 / 错误码 / 契约测试；**跨契约直读对方内部状态 = 违规**。
> 本文是索引与判定规则，具体 schema 以「事实源」列为唯一权威。

## 1. 契约总表

| # | 契约 | 事实源（唯一权威） | 生成物 / 实现 | 消费方 | 版本 | 错误码 | 契约测试 |
|---|---|---|---|---|---|---|---|
| ① | **Flutter ↔ 原生帧/输入/控制**（IPC） | `docs/contracts.md` 本章 + `native/common/include/nycdesk/media/interfaces.hpp`（C++ 侧冻结签名） | C++：`MediaEngine`/`CaptureBackend`/`InputBackend` + `CreateMediaEngine()`；Dart：`apps/desktop_ui/lib/`（P1 落地 Dart 侧 stub） | Dart UI ↔ Win/Linux/Android 媒体引擎 | IPC-v1（P1 实现通道，P0 只冻结签名） | `errors.toml` 全部 + `Status`（C++，见 `nycdesk/common/status.hpp`） | `tests/native/`（C++ 接口面）+ P1 的 IPC 端到端测试 |
| ② | **控制协议 v1**（会话消息 10 条） | `protocol/schema/protocol.toml` 的 `[session.*]` | Go `messages_gen.go` / C++ `protocol_gen.hpp` / Dart `messages_gen.dart` | 三端客户端 + 契约测试 | `protocol_version=1`, `schema_rev=1` | `errors.toml`（13 条） | `tools/ci/contract_check.py`（符号数/manifest 哈希）+ `gen.py --check` |
| ③ | **媒体包格式**（16 字节包头 + 分片） | `protocol/schema/protocol.toml` 的 `[media.header]` + `[constants]` | C++ `MediaHeader` + `PackMediaHeader`/`UnpackMediaHeader`；Go `MediaHeader` + `Pack/UnpackMediaHeader`；Dart `MediaHeader` | Win/Linux/Android 媒体引擎 ↔ 传输层 | `schema_rev=1`，包头 16B 小端 | `errors.toml` 中的 `CODEC_UNSUPPORTED`/`NETWORK_UNREACHABLE`/`RELAY_REQUIRED` | `static_assert(sizeof(MediaHeader)==kMediaHeaderSize)`（编译期）+ `tests/native/frame_assembler_test.cpp`（P2 前补 pack/unpack 往返） |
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

修饰键不走 `code`：`Modifiers{ctrl,shift,alt,meta}` 描述的是**这次按键事件发生时的修饰键状态**，
平台层负责把它同步成真实按下状态，并且**只能抬起自己按下的修饰键**（用户手按着 Ctrl 时，
远端一个无修饰键的事件不能把本地 Ctrl 强制抬起）。实现见 `native/win_media/input_win.cpp`，
真机验证见 `reports/stage-c-gcad0-local.md` §6.7。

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
