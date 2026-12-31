---
status: current
as_of: 2026-12-10
owner: project-maintainer
scope: 五份接口契约的索引与判定规则；schema 以 protocol/schema/*.toml 为唯一权威
---

# NYCDesk 接口契约索引

本文是**索引与判定规则**，不是 schema 的第二份拷贝。消息号、字段、错误码以
`protocol/schema/protocol.toml`、`protocol/schema/errors.toml` 为唯一权威；
生成物由 `python protocol/codegen/gen.py` 产出，改生成物即违约。
当前版本以仓库根 `VERSION` 为准（当前版本：0.6.2）；协议 `schema_rev=38`、`protocol_version=2`。

## 1. 契约总表

| # | 契约 | 事实源（唯一权威） | 生成物 / 实现 | 消费方 | 版本口径 |
|---|---|---|---|---|---|
| ① | **Flutter ↔ 原生 FFI**（帧/输入/事件） | `native/ffi/nycdesk_ffi.h` + `docs/desktop-ffi-v1.md` | `native/common` 的 `MediaEngine`/`CaptureBackend`/`InputBackend`；Dart `apps/desktop_ui/lib/native/` | Dart UI ↔ Win/Linux 媒体引擎 | ABI 主版本 1；ABI 号 `0x00010025`（v1.28 跨机复制双向补齐 `nycdesk_transfer_send_to` / `nycdesk_file_get`；v1.29 画面开关 `nycdesk_video_enable`；v1.30 扬声器 loopback `nycdesk_audio_start_ex`；v1.31 摄像头遮挡 `NycdeskCameraStatus.occluded`，无新增导出；v1.32 隐私屏 `nycdesk_privacy_screen_*` 4 个导出 + `NycdeskPrivacyScreenStatus` + `NYCDESK_EVENT_PRIVACY_SCREEN_STATE`；v1.33 隐私屏补强 `nycdesk_privacy_screen_set_ex` + `NycdeskPrivacyScreenStatus.input_blocked`；v1.34 锁屏远端 `nycdesk_lock_screen_*` 4 个导出 + `NycdeskLockState` + `NYCDESK_EVENT_LOCK_SCREEN_STATE` / `NYCDESK_EVENT_LOCK_STATE`；v1.35 解锁服务 `nycdesk_unlock_service_*` 5 个导出 + `NycdeskUnlockServiceStatus` + `NYCDESK_EVENT_UNLOCK_SERVICE_STATE`；v1.36 远程解锁 `nycdesk_unlock_*` 4 个导出 + `NycdeskUnlockState` + `NYCDESK_EVENT_UNLOCK_STATE`，口令只以 UTF-8 字节 + 显式长度进入 FFI、明文会话 fail-closed；v1.37 桌面端录像 `nycdesk_record_*` 6 个导出 + `NycdeskRecordingStatus` + `NYCDESK_EVENT_RECORDING_STATE`，压缩帧旁路写单轨 H.264 MP4、不重编码不含音频）；`NYCDESK_FFI_VERSION_MINOR` 与 ABI 号一起抬（v1.37 = 37 / 0x00010025；共 126 个导出） |
| ② | **控制协议 v2**（会话消息） | `protocol/schema/protocol.toml` 的 `[session.*]` | `server/signaling/internal/protocol/messages_gen.go`、`native/common/include/nycdesk/protocol_gen.hpp`、`apps/desktop_ui/lib/protocol/gen/messages_gen.dart` | 三端客户端 + 契约测试 | `protocol_version=2`、`schema_rev=38`；会话消息 68 条（id 1–68） |
| ③ | **媒体包格式**（20 B 头 + 分片） | `protocol/schema/protocol.toml` 的 `[media.header]` + `[constants]` | 三语言生成结构体 + `Pack/UnpackMediaHeader` | Win/Linux/Android 媒体引擎 ↔ 传输层 | 头 20 B 小端；`max_fragment_payload=1200`；`MediaKind` 三值；流 0/1/3 |
| ④ | **信令消息** | `protocol/schema/protocol.toml` 的 `[signaling.*]` | `server/signaling/internal/protocol/messages_gen.go`（`Signaling*` 前缀）+ C++/Dart 同名类型 | 信令服务器 ↔ 三端客户端 | 15 条（id 101–115）；与 ② 共用错误码 |
| ⑤ | **服务 IPC / 远程解锁** | `native/unlock_service/README.md`（阶段 1 已实现） | `native/unlock_service` 的命名管道 + HMAC-SHA256 + 会话内助手 | 宿主 ↔ SYSTEM 助手服务 | 阶段 2 安全桌面 `DEFERRED`；v0 预研稿已随 2026-12-24 过期文档清理删除 |

错误码只有一份：`protocol/schema/errors.toml`，当前 **53 条**（含 `AUTH_FAILED`、`BUSY`、
`VERSION_UNSUPPORTED`、`TLS_PIN_MISMATCH`、`IDENTITY_CHANGED` 等）。信令与控制消息共用
同一套 `ErrorCode`，信令侧不得另定义。

## 2. 跨契约红线（任一即违规）

1. 平台层（`native/win_media`、`native/linux_media`、`apps/android/app/src/main`）不得绕过
   `MediaEngine`/`CaptureBackend`/`InputBackend` 直接读会话状态或协议结构。
2. Dart/Kotlin 不得手写 `protocol.toml` 的镜像结构体；协议字段只能来自生成物。
3. 传输层不得解析控制协议语义（只搬字节）；控制层不得依赖传输实现类型。
4. 信令消息与控制消息共享 `MsgID` 空间与错误码；不允许信令侧另定一套。
5. 契约变更必须先改 `protocol/schema/*.toml`，再 `python protocol/codegen/gen.py` 重新生成，
   最后跑 `tools/ci/contract_check.py` 与 `python protocol/codegen/gen.py --check`。

## 3. 层级归属（判据表）

| 判定问题 | 答案落点 |
|---|---|
| 这段代码只调 OS API 吗？ | 是 → platform 层（`native/win_media` / `native/linux_media` / `apps/android/app/src/main`） |
| 这段代码与 OS 无关、且两端都要用吗？ | 是 → `native/common`（C++）或 Dart 共享层 |
| 这段代码只在 Go 信令服务器跑吗？ | 是 → `server/signaling/internal/`（薄壳不含业务判断） |
| 这是消息结构体 / 错误码 / 常量 / profile 参数吗？ | 是 → **只能是生成物**，源在 `protocol/` |
| 这是 CAD 与 Office 的差异吗？ | 是 → **配置数据**（`protocol/profiles.toml`），禁止代码分支 |
| 这段是 UI 吗？ | 是 → `apps/desktop_ui/lib/` 或 `apps/android/app/src/main/java/com/nycdesk/app/view/`，且任何帧不得经过 Flutter 图像管线 |

## 4. 输入契约

### 4.1 扫描码

`InputBackend::Key(ScanCode code, bool down, Modifiers modifiers)` 的 `code` 是平台无关的
**PC set-1 扫描码**，不是虚拟键码、不是 UTF-16 字符。编码约定：

| 位 | 含义 |
|---|---|
| `0x00FF` | set-1 扫描码（`0x01..0x7F` 常见，`0x00` 非法） |
| `0x0100` | E0 前缀扩展位（Linux 侧对应扩展码） |
| 其余位 | 必须为 0 |

例子：`A=0x001E`、左方向键 `0x014B`、小键盘回车 `0x011C`。**`0xE04B` 是错误写法**：
E0 是 PS/2 流里的前缀字节，本约定把它折叠成 bit 8，所以左方向键是 `0x4B | 0x0100`。
高字节只允许 `0x00`/`0x01`，其余一律 `InvalidArgument`（`native/common/include/nycdesk/media/scancode.hpp`
的 `IsValidScanCode`）。三端表与 `tests/fixtures/keymap/scancode_contract.json`（102 条键位）
由 `tools/ci/check_scancodes.py` 双向核对；改表先改 fixture。

### 4.2 绝对坐标

`session.input` 的 `x_norm`/`y_norm`（0..10000）是**唯一**绝对坐标字段，`x`/`y` 是废弃兼容位
（恒 0，不得据此定位）。不是每一帧都会定位：

| kind | 坐标的作用 |
|---|---|
| `MouseMove` 且 `dx==0 && dy==0` | 绝对定位：把远端光标移到该点 |
| `MouseMove` 且 `dx/dy` 非 0 | 相对位移，坐标字段忽略 |
| `MouseButton`/`MouseWheel`/`Key`/`ReleaseAll` | 不定位：只把挂起的 `MouseMove` 落地，再在当前光标处动作 |

推论：**点击前必须先发一条绝对 `MouseMove`**，不能因为「落点没变」就省略。生产者仍必须填
`x_norm/y_norm`（schema 的 required 位），但按钮帧里的值只用于诊断。

### 4.3 长按重复

被控端 `SendInput` 一次只注入一条 KEYDOWN，没有键盘驱动的重复定时器。主控端负责补发：
`kKeyRepeatInitialDelay = 500 ms`、`kKeyRepeatInterval = 33 ms`
（`apps/desktop_ui/lib/src/session/key_repeat.dart`）。系统报的 `KeyRepeatEvent` 一律丢弃，
修饰键不补发。

### 4.4 文本替换与跨通道去重

- `session.text.replace_len` 是**被控端必须执行的删除量**：先从本会话已注入的文本尾部删掉
  这么多 UTF-16 码元，再注入 `text`；`text` 为空 + `replace_len>0` 是纯删除。
- 删除量的证据只能来自被控端自己的记录；`replace_len` 超出已注入文本时只删能对上的部分并打一行
  日志，不补猜测性退格。
- 同一个物理键不得在两条通道各来一遍：上屏文本带 `covered_key`（产生该字符的物理键扫描码，
  `0` = 不是按键产生的），由被控端按「本会话该扫描码是否注入成功」去重，不看时间窗口。
- 输入队列没排空时文本帧一条都不发：顺序由发送端保证，`covered_key` 只是补丁。

### 4.5 鼠标锁定（M4）的坐标口径

| 项 | 口径 |
|---|---|
| 矩形坐标系 | 客户端物理像素，窗口内容区左上角为原点，右/下开区间 |
| 谁算矩形 | Dart 算视频区内容矩形 × devicePixelRatio；runner 只做一次 `ClientToScreen` |
| 夹取实现 | `windows/runner/CursorClipBridge`（`nycdesk/cursor_clip` → Win32 `ClipCursor`） |
| 相对位移 | Raw Input `llLastX/llLastY` → `nycdesk_input_forward_relative` 直送 `session.input` |
| 失败语义 | 夹取被系统拒绝 → 不进入锁定态（「显示已锁定、光标却能跑出窗口」比不锁更危险） |
| 必须清除 | Esc、解锁、dispose、会话结束、应用/窗口失焦、看门狗、窗口销毁、进程退出 |
| 藏不藏本地光标 | 只当被控端真的把光标画进帧才藏（`session.start.cursor_baked`） |

## 5. 常量真值

下面这些值同时被文档与代码引用，唯一真值在 `tools/ci/semantic_pairs.toml` 指定的那一侧
（fixture / Dart / Kotlin / 单源文件）。`tools/ci/docs_drift.py` 会核对本文写的值；
`tools/ci/semantic_sync.py` 核对 Dart 与 Kotlin 两侧是否同值 —— 两条检查不重叠。

| 常量 | 值 | 真值来源 |
|---|---|---|
| `paircode.min_length=6` | 6 | `tests/fixtures/paircode_vectors.json` |
| `paircode.max_length=64` | 64 | 同上 |
| `paircode.generated_length=8` | 8 | 同上 |
| `protocol.version=2` | 2 | `protocol/schema/protocol.toml` → Dart 生成物 |
| `protocol.max_fragment_payload=1200` | 1200 | 同上 |
| `protocol.scancode_extended_bit=0x0100` | 256 | 同上 |
| `network.default_listen_port=7812` | 7812 | `apps/desktop_ui/lib/src/controlled/listen_port.dart` |
| `network.default_direct_port=7812` | 7812 | 同上 |
| `timeout.heartbeat_ms=3000` | 3000 | `protocol/schema/protocol.toml` → Dart 生成物 |
| `endpoint.schema=1` | 1 | `apps/android/app/src/main/java/com/nycdesk/app/net/EndpointConfig.kt` |
| `endpoint.max_pins=4` | 4 | 同上 |
| `profile.office.max_width=1920` | 1920 | `protocol/profiles.toml` → Dart 生成物 |
| `profile.office.fps=30` | 30 | 同上 |
| `profile.office.bitrate_kbps=8000` | 8000 | 同上 |

## 6. 门禁与当前数字

门禁清单与顺序的唯一真源是 `tools/ci/runall.py` 的 `GATES`；道数、selftest 条数、dup 余量、
平台 LOC 等**当期数字只写在** [`DOC/STATUS.md`](../DOC/STATUS.md) §2，本文不复制。
与契约直接相关的门禁：

- `contract_check.py`：`gen.py --check` 零漂移 + `manifest.json` 哈希 + 生成物符号数。
- `semantic_sync.py`：`tools/ci/semantic_pairs.toml` 里 44 组跨端同语义配对（Dart ↔ Kotlin）。
  该文件同时带 `[floors]`：**按类别**的下限，删掉任何一组都会让它那一类低于下限并点名类别；
  没登记过下限的新类别同样判红（2026-12-13 之前只有一个总数下限 8，44 组能删到 8 组不报错）。
- `check_scancodes.py`：三端扫描码表与 `tests/fixtures/keymap/scancode_contract.json` 双向核对。
- `dupcheck.py` / `boundary_check.py` / `common_sync.py` / `metrics.py`：重复、层次、平台清单与复用率。
  `boundary_check.py` 的去注释器认字符串/字符字面量/raw 串/`${...}` 模板：**字符串里的 `//` 与 `/*`
  不是注释**（2026-12-13 之前 `MainActivity.kt` 的一行 `type = "*/*"` 让它后面 34 行真实代码对规则不可见）。

阈值在 `tools/ci/rules.toml`，锁在 `tools/ci/rules.lock.json`；改阈值必须同时更新锁并写明理由。
锁覆盖的是**判据的输入**，不只是 `rules.toml`：`dup_baseline.json`（棘轮基线）、
`semantic_pairs.toml`（按 `pair.<name>` 与 `floors.<类别>` 逐条）、`tools/release/changelog.sh` 的
`CLIFF_PIN`、`native/win_media/common_sources_excluded.txt`（`common_sync` 的排除名单）。
`dup` 的余量黄线（`yellow_headroom`）与棘轮下降线（`baseline_drop_max`）也在 `[dup]` 里，脚本不设默认值。
本机跑全量：`python tools/ci/runall.py`；只跑一部分首行会打 `PARTIAL:`，不要冒充全绿。

## 7. 变更流程

1. 先改 `protocol/schema/*.toml`（或 `protocol/profiles.toml`），不在生成物上手改。
2. 跑 `python protocol/codegen/gen.py`；`python protocol/codegen/gen.py --check` 必须零漂移。
3. 改三端消费代码；需要新常量时先登记到 `tools/ci/semantic_pairs.toml`，再让文档与代码引用它。
4. 跑 `python tools/ci/runall.py` 与 `--selftest`；数字写进 `DOC/STATUS.md`，本文只留判定规则。
5. 任何文档里写的机制必须能在代码里 grep 到；grep 不到就改文档或补实现，不许留着。
