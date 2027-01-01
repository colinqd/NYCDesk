---
status: current
as_of: 2026-12-10
owner: project-maintainer
scope: 一条 TLS 会话上的发送档位、媒体流与光标通道；协议事实源是 protocol/schema/protocol.toml
---

# 会话逻辑通道（发送档位 / 媒体流 / 光标）

本文按 **2026-12-10 的代码**重写，只写能在代码里核对的东西。协议字段与消息号以
`protocol/schema/protocol.toml` 为唯一事实源，生成物由 `python protocol/codegen/gen.py` 产出；
本文不复制 schema 的完整字段表（那份表由 `protocol/gen/manifest.json` 与三语言生成物共同校验）。
当前 `schema_rev=38`、`protocol_version=2`，会话消息 68 条（id 1–68）、信令消息 15 条（101–115）。

## 1. 为什么需要「档位」而不是多条 TCP 连接

产品只有一条 TLS/TCP 会话。视频、音频、文件、输入与光标都写同一条字节流，TCP 保证有序，
所以「谁先写」就是「谁先到」。一个 120 KB 的关键帧在慢链路上要写几秒，如果鼠标移动排在它后面，
这几秒里指针不动 —— 这是队头阻塞，不是带宽不足。

实现上不切连接，而是把发送队列分成五个 **SendClass** 档位，每一拍按固定顺序各取一点：

| 档位 | 装什么 | 队列/丢弃口径 | 代码 |
|---|---|---|---|
| `Reliable` | 会话 JSON（start/config/input/text/控制/统计/光标…） | **不丢**；队列满时 `Send` 返回 `Busy`，调用方保留状态 | `native/common/include/nycdesk/transport/message_sink.hpp`、`native/common/src/transport/send_queue.cpp` |
| `Audio` | 麦克风 AAC-LC 帧（媒体头 `kind=Audio`、`stream_id=3`） | 一帧 21 ms；背压时由采集侧丢帧，队列不无限增长 | 同上 + `protocol/schema/protocol.toml` 的 `session.audio_*` |
| `Camera` | 摄像头帧（媒体头 `kind=Video`、`stream_id=1`） | 背压时**至少放行一条**，每拍有 burst 上限 | `native/common/src/session/host_runner.cpp` 的 `camera_tx` |
| `File` | `session.file_chunk` / `session.file_done` | 每拍最多 `file_burst_chunks` 块，满了就整段让路 | `native/common/src/session/file_transfer.cpp` |
| `Video` | 桌面帧分片（媒体头 `kind=Video`、`stream_id=0`） | 每拍只让一个分片通过；分片本身不可再切 | `native/common/src/transport/send_queue.cpp` |

优先级是 **Reliable > Audio > Camera > File > Video**（`SendQueue::Pump` 的取队列顺序）。
`Camera` 的枚举值是 4，但优先级排在 `File` 之前：摄像头是实时画面，文件传输是后台任务。
音频排在文件之前：一帧音频 21 ms，排在 512 KB 文件块后面就是几秒静音。

## 2. 一拍里发生了什么

`SendQueue::Pump()` 按下面的顺序取，直到本拍预算用完或没有东西可发：

1. `Reliable`：一轮内全部发掉（输入不能等下一轮），但受 `max_bytes_per_pump` 约束。
2. `Audio`：一轮内全部发掉；通道已背压时停止，由音频侧自己丢帧。
3. `Camera`：通道背压时也至少放行一条（`camera_floor_taken` 保证整拍只给一次保底），
   否则桌面视频会把通道缓冲顶满，摄像头被整段跳过，用户看到「已打开、0 帧」。
4. `File`：每次最多 `file_burst_chunks` 块，每块之前重新检查通道是否已满。
5. `Video`：只发一个分片；通道背压时这一拍不碰视频。

所以「视频被插队」不是靠线程抢锁，而是靠**每拍固定让路**：小消息先写，写完再继续下一个视频分片。
分片边界仍由媒体头定义（`max_fragment_payload=1200`），让路粒度不等于切分片。

## 3. 媒体帧格式

- 每个媒体帧是 `[u32 len][MediaHeader(20B) + payload]`，`MediaHeader` 固定 20 字节、小端、
  offset 连续（见 `protocol/schema/protocol.toml` 的 `[media.header]`）。
- `MediaKind` 只有 `Video / Audio / Control` 三种；摄像头不是第四种 kind，而是
  `kind=Video` + `stream_id=1`。桌面是 `stream_id=0`，音频是 `stream_id=3`。
- 一个帧由若干分片组成，末片带 `EndOfFrame`；`max_fragment_payload` 是**载荷**上限，
  不含 20 字节头。
- 三个平台共用同一份生成结构体（C++ `protocol_gen.hpp`、Go `messages_gen.go`、
  Dart `messages_gen.dart`），手写媒体头即违规（`tools/ci/contract_check.py` 会拦）。

## 4. 光标通道

### 4.1 消息与消息号

光标**不是**新的 SendClass：它是 `Reliable` 档上的高频 JSON 消息，发送端用单槽只保留最新值。
四条消息在 `protocol/schema/protocol.toml` 的 `session` 表里：

| 消息 | id | 方向 | 作用 |
|---|---|---|---|
| `session.cursor` | 42 | 被控端 → 主控端 | 位置、可见性、`shape_id`、`pts_us`、`transform_version`、`display_id`、`seq` |
| `session.cursor_shape` | 43 | 被控端 → 主控端 | 形状位图（BGRA）+ 尺寸 + 热点，按内容哈希去重 |
| `session.cursor_shape_request` | 44 | 主控端 → 被控端 | 按 `shape_id` 要回被 LRU 淘汰的形状；`shape_id=0` 是协商信号 |
| `session.cursor_fallback` | 45 | 被控端 → 主控端 | 运行期回退：`baked`、`reason`、`last_seq`、`timestamp_us` |

`CursorFallbackReason` 当前只有 `IdleTimeout` 与 `SendFailed` 两个值（`protocol.toml` 的
`enums` 段）。没有生产者的枚举值不要写进文档，也不要留在 schema 里。

### 4.2 发送侧（被控端）

实现：`native/common/include/nycdesk/session/cursor_channel.hpp`、
`native/common/src/session/cursor_channel.cpp`。

- 采样上限 60 Hz（`kCursorMaxHz`）：新的位置覆盖单槽里的旧值，没变的状态不产生流量。
- 每 1 秒发一条**心跳**（`kCursorKeepaliveUs`）：静止桌面也要有「通道还活着」的证据，
  否则无法区分「静止」与「断了」。
- 通道启用后 **3 秒**没有新的 cursor 上线（`kCursorIdleFallbackUs`），或本轮出现过发送失败，
  就切回烘焙并发 `session.cursor_fallback`；`baked` 如实反映被控端当前是否把指针画进帧。
  `last_seq` 让主控端丢掉回退前迟到的 cursor。
- 形状按内容哈希（像素 + 尺寸 + 热点）计算 `shape_id`，同一个 id 只发一次；被控端保留最近
  16 个形状（`kCursorShapeHistory`），主控端按 `shape_id` 要回时先在这里找。
- `transform_version` 只在**视频几何变化**时 +1（分辨率、letterbox、换屏、DPI、`--max-width`
  生效/失效）；`pts_us` 取采样时最近一帧已产出的视频时间线，按毫秒截断（帧头是毫秒）。

### 4.3 接收侧（主控端）

- 桌面：`apps/desktop_ui/lib/src/session/remote_cursor.dart`。
- Android：`apps/android/app/src/main/java/com/nycdesk/app/net/CursorChannel.kt`。
- 缓存 32 张形状（LRU，`CursorChannel.DEFAULT_CAPACITY`）；被淘汰后再遇到同一个 `shape_id`
  就发 `session.cursor_shape_request`，不许把热点当 (0,0) 硬画。
- 只有同时满足 `enabled && visible && shape_id != 0 && 尺寸有效` 才画；`transform_version`
  或 `display_id` 与当前帧不一致时不画，等下一帧对齐。
- `pts_us` 对齐：只有当正在显示的帧的 `pts_us >= cursor.pts_us` 时才落地；帧比光标旧时保持
  上一个位置（宁可慢一帧，不画错位置）。
  **Android 例外（50ms 兜底，NYCD-507）**：从第一条被压住的 cursor 到达起算墙钟，等满
  50ms（`CursorChannel.PTS_WAIT_TIMEOUT_MS`，后来者覆盖 pending 不重置计时）仍未等到
  pts 足够的帧时，把最新 pending 直接画在当前画面上（指针最多领先画面 50ms）；
  `presented < 0`（还没有任何帧上屏）仍不画，形状未到仍等形状。超时落地时 `cursor_rx`
  日志的 `pts` 可大于 `presented`，并用 `timeout=<累计次数>` 记录。桌面/C++ 实现没有
  这条兜底，仍严格按 `presented >= cursor.pts` 对齐。
- 协商：主控端在 `session.start` 之后发一条 `shape_id=0` 的 `cursor_shape_request`；
  被控端只有在 `SetCursorBaking(false)` 成功后才启用通道，并在回发的 `session.start` 里把
  `cursor_baked` 改成 `false`。老客户端一条都不发，被控端保持烘焙，指针不会消失。

### 4.4 降级与回退

1. **协商期**：客户端不支持光标通道 → 被控端全程 `cursor_baked=true`，客户端不隐藏本地光标。
   WGC 拿不到 `IGraphicsCaptureSession2` 时 `SetCursorBaking(false)` 返回 `NotSupported`，
   通道不启用，`cursor_baked` 保持 `true`。
2. **运行期**（COL-228 引入，历史 `schema_rev 27`）：3 秒无 cursor 或发送失败 → 被控端切回烘焙并发
   `session.cursor_fallback{baked, reason, last_seq, timestamp_us}`；主控端收起本地合成光标。
   回退后主控端 1 秒重发协商信号即可再激活，一次回退不锁死。
3. **互斥**：`cursor_baked` 与光标通道互斥；客户端在收到 `cursor_baked=false` 之前一个像素都不画。

## 5. 文件传输

文件传输走 `File` 档，但 `session.file_offer/accept/reject/cancel` 是控制消息（`Reliable`），
只有 `file_chunk` 与 `file_done` 走 `File` 档。每次传输结束（成功或失败）打一行：

```
file_transfer_result send_ok=… send_chunks=… send_bytes=… recv_ok=… recv_files=…
  recv_chunks=… recv_bytes=… recv_resumed=… send_rounds=… send_pumps=…
  send_busy_ms=… credit_rounds=… recv_accepts=… recv_write_ms=… recv_verify_ms=…
```

字段定义在 `native/common/src/session/file_transfer.cpp`；`send_rounds` 只数真正推进过偏移的
`Pump`，`send_pumps` 是调用总次数，两者相减才是空转。读这三个数与 `credit_rounds` 能分开
「发送端慢」「通道慢」「接收端落盘慢」，不要只看总时长。

桌面被控端（GUI「允许被控」）默认开启文件通道：`controlledHostArguments()` 恒定带
`--allow-file-transfer`，浏览根缺省是整机（Windows 全部盘符 / POSIX `/`；`--browse-root <dir>` 可显式限制到目录）、接收目录是 `Downloads\NYCDesk-recv`。
口径、实现与风险声明原在受控模式文档 §9（已随 2026-12-24 过期文档清理删除）。

跨会话自动续传（`session.file_resume`，id 62）**保留未实现**：native 会话不发送也不处理，
不排期；续传只靠同名 `file_offer` 与接收端磁盘上的 `.part`（见
`native/common/include/nycdesk/session/file_channel.hpp`）。

## 5.5 画面开关 video_enable（schema_rev 36（历史），NYCD-433 任务 B）

`session.video_enable`(68，双向声明，PR-1 只实现主控端→被控端) 是画面这一路的总闸：

* **off = 全链路无采屏**（2026-12-27 拍板，NYCD-443）：被控端对桌面采集后端调
  `Shutdown`（WGC/DXGI 的重复 Init 本来就是设计的重启路径）、泵门整拍跳过；
  锁屏共享活着时连共享段采集与 SYSTEM 助手一起收（`lock_screen share=off why=video_off`），
  输入钉在「拒绝本地」不变；画面关着期间锁屏看门狗**不启动**共享助手、不 Init 共享段。
  键鼠不受影响——输入是会话的常驻能力，「不开画面也能控制」是任务 B 的验收项。
* **on = 恢复**：重走 `Init`（按当前 `capture_display_id`）并强制 IDR——对端解码器在
  断流期间丢了参考帧，从 P 帧接着解只会满屏马赛克。恢复时锁屏流程照常起助手。
* **初始同步**：lane 的默认态是 off，所以主控端在会话建立/重连后按当前 lane 状态补发
  一次（`video_enable off detail="session start lane off"`）——没有这一步，被控端会从
  第一拍起照采照发（443 medium 1）。同一会话代次只发一条；用户再点开关走 toggle。
* **兼容性**：老被控端收到回 VERSION_UNSUPPORTED（非致命，会话继续）；新端发出的
  `audio_start.source` / `AudioDevice.endpoint` 会多写缺省字段，老对端忽略未知键。
* 主控端侧没有 handler/泵门：收到（被控端方向，阶段 2 之前不会发生）按"没有处理器的
  已注册消息"静默忽略。

## 5.6 摄像头遮挡检测（schema_rev 37，NYCD-446）

`session.camera_state` 增加可选 `occluded`（bool，缺省 false）。宿主在摄像头会话内
周期检测遮挡，双信号：

* **硬件信号**：Windows 上经 Media Foundation 的 `MFCreateCameraOcclusionStateMonitor`
  （`mfsensorgroup.dll`，动态加载；Win10 1809 没有该导出 → 跳过）。它挂在已激活的
  摄像头上，给出与 WinRT `CameraOcclusionInfo` 同一份硬件状态（隐私开关/合盖）。
  为什么不用 WinRT `CameraOcclusionInfo`：它只能经 `MediaCapture` 拿到，而摄像头已被
  MF SourceReader 占用时 `MediaCapture` 只能以 `SharedReadOnly` 初始化，实测该模式下
  `GetState()` 恒返回 `IsOccluded=false`；MF 监视器没有这个问题。
  **硬件可用时以硬件为准**（硬件接口就是事实源），像素结果不参与；硬件状态变化需要
  连续 2 次 250ms 轮询一致才生效（去抖，避免快速推拉闪烁/刷日志），首次可用时的初始
  状态立即生效。
* **像素回退**：仅在硬件信号不可用（如 Win10 1809）时作为判据。BGRA 帧 luma 均值 ≤ 16
  且标准差 ≤ 8（NYCD-445 实测遮挡帧 mean 11.25 / sd 6.5；正常室内通常 sd > 8），
  连续 8 帧才触发；任一帧不满足立即清除。合成摄像头（`camera_id` 以 `synthetic:` 开头）
  显式豁免，永不报遮挡。

遮挡状态变化时宿主发一条 `state=Streaming` 的 `camera_state`（`occluded=true/false`），
与起流响应同一条通道；主控端在摄像头窗口显示覆盖层「摄像头画面被遮挡：请打开被控端
机身的摄像头隐私开关/挡板」，解除后自动消失。老被控端不带 `occluded` 时按未遮挡解释。
起流/停流/失败都重置遮挡状态；已 streaming 且同设备的幂等 `camera_start` 保留当前遮挡
状态（响应带当前 `occluded`，不清覆盖层）；失败态不携带旧遮挡状态。

## 5.7 隐私屏补强（schema_rev 38，NYCD-463）

`session.privacy_screen` 增加两个可选字段，`session.privacy_screen_ack` 增加一个：

* `block_input`（bool，缺省 false = 老行为）：true = 同时禁用被控端本地键鼠。被控端用
  `WH_KEYBOARD_LL` + `WH_MOUSE_LL` 低级钩子只吞**非注入**事件（无 `LLKHF_INJECTED` /
  `LLMHF_INJECTED` / `LOWER_IL_INJECTED` 标志），远程 `SendInput` 注入照常放行。
  `enabled=false` 时一律撤钩子；`enabled=true` 且 `block_input` 从 true 改 false 只撤钩子、
  遮罩保留。钩子装在遮罩线程（已有 `GetMessageW` 循环），随遮罩同一 RAII 在会话结束/断开/
  进程退出时自动撤掉。逃生口：Ctrl+Alt+Del（SAS）由系统直接送到 Winlogon 安全桌面，低级
  钩子不跨桌面，拦不了 —— 这是天然逃生口。局限：Raw Input / 驱动级输入可能绕过钩子；
  触摸/笔转鼠标事件是否带 INJECTED 标志需真机验证。
* `monitors`（`list<u32>`，预留）：只遮这些显示器 id；缺省/空 = 全部。**当前实现恒覆盖
  整块虚拟桌面**（多显示器选择本批只留接口不实现），字段为后续扩展预留。
* `input_blocked`（bool，ack）：本地键鼠是否**实际**被禁用（钩子装没装上），不是回显请求。
  宿主审计行 `privacy_screen requested ... block_input=… input_blocked=…` 同时记录请求值与
  实际值。

### 5.7.1 主控端 UI 口径（NYCD-468：桌面 + Android）

两端都在隐私屏那一行旁边补了两个开关，**默认都开**：

* **「禁用本地键鼠」**：默认开，隐私屏请求一律带 `block_input=true`（`enabled=false` 也带当前
  值）。隐私屏开着时切这个开关会立刻重发一条 `enabled=true` + 新 `block_input` 的请求；隐私屏
  关着时只记偏好。界面状态文案以 ack 的 `input_blocked` 为准，不是开关值：`input_blocked=true`
  →「本地键鼠已禁用」；请求了禁用但 ack 回 `input_blocked=false` →「本地键鼠未禁用（被控端
  未能拦截）」；开关关着 →「本地键鼠未禁用」；失败时保持远端实际状态。老被控端 ack 不带
  `input_blocked` 时按 false（未能拦截）显示。桌面端老 DLL 缺 `nycdesk_privacy_screen_set_ex`
  时返回 `NYCDESK_ERR_UNSUPPORTED` 并提示更新桌面组件，**不静默降级成只遮罩**；Android 直接
  发 `block_input` 字段，老被控端忽略该字段、ack 缺 `input_blocked` 时显示「未能拦截」。
* **「隐私屏时静音被控端」**：默认开。联动只看 ack 之后的实际隐私屏状态（不是点击）：隐私屏
  变开时，`host_audio_state` 已知未静音 → 发 `host_audio mute` 并记为本端联动；已知已静音 →
  不动；状态未知/在途 → 等 `host_audio_state` 回执再决定。隐私屏关、开关关掉、会话结束/断开
  时只恢复**本端联动静音的那一次**（发 `host_audio unmute`）；被控端本来就静音的不动，关屏
  也不取消。隐私屏还开着时用户手动取消静音（或静音未生效）会清掉「本端联动」标记，关屏不再
  补发 unmute。桌面端走已有 `nycdesk_host_audio_set_muted` 导出，Android 走已有 `host_audio`
  消息，均不新增协议/FFI 导出。

自定义隐私画面（被控端本地配置）：`host-settings.json` 的 `privacy_text` / `privacy_image`
（PNG/JPG 本地路径），或宿主 CLI `--privacy-text` / `--privacy-image` 覆盖（仅本次运行）。
有图片 → WIC 解码居中按比例缩放绘制；无图片有文本 → 绘制多行文本；都没有 → 默认纯黑、
不画任何文字；图片加载失败保持纯黑并打一行日志
（`privacy_screen image_fallback path=… hr=…`）。只读本地文件，不做网络拉取。

## 5.8 解锁服务（schema_rev 14，NYCD-469）

`session.unlock_service_get`(22) / `session.unlock_service_set`(23) / `session.unlock_service_state`(24)
是主控端查询 / 启停被控端远程解锁服务（Windows SYSTEM 服务 `NYCDeskInput`）的协议族，
schema_rev 14 起就有，宿主（`host_runner.cpp` 的 `SetUnlockServiceHandler` →
`session_control_win.cpp` 的 `QueryUnlockService` / `SetUnlockServiceEnabled`）与 Android 主控端
早已实现；NYCD-469 补的是桌面主控端入口（FFI v1.35 + `peer_session` + `client_runner` + Dart）。

* `unlock_service_state` 的 `running` 是 SCM 真值（服务跑没跑），`available` 是此刻能不能真的
  解锁（在跑 + 有交互会话），两者必须分开：服务在跑但无交互会话时下一步是「去被控端登录」，
  服务停了下一步是「去启动服务」。`reason` 是 SCM 的人类可读说明，**绝不含口令/密钥/管道名**。
* `get` 与 `set` 共用同一条回包（`seq` 原样回显，主控端在会话内单调分配）；同一时刻只允许
  一个在途请求。**set 失败时回包仍是 SCM 真值**（例如权限不足时 `running` 保持原状态、`reason`
  写明需要管理员权限）—— 界面不得乐观置位，也不得回滚成请求前的旧值。
* `set` 会启停被控端 SYSTEM 服务，属于高影响操作：桌面主控端在面板「被控端解锁服务」开关上
  二次确认后才发请求，文案写明「被控端（对方机器）…不是本机设置」，与设置页本机的
  `UnlockServiceControl`（「接受远程解锁请求」，走本机 ctl 子进程）区分开，两者不共用状态。
* 桌面主控端在打开控制面板时发 `get` 查真值（可点刷新按钮重查）；按 `seq` 丢弃迟到/重复状态
  （新会话的 FFI 重置事件把水位清零）。`set` 失败按 `reason` 分类提示（权限不足 /
  AccessDenied、未安装、超时、版本不支持）。
* 协议里没有 `ok` / `error_code`：FFI 快照的 `error_code` 只区分
  `NONE` / `UNSUPPORTED`（老被控端 `VERSION_UNSUPPORTED` / `CAPABILITY_UNSUPPORTED`）/
  `FAILED`（请求目标与回包 `running` 不一致，即 set 未达到目标）。

## 5.9 远程解锁（schema_rev 14，NYCD-471）

`session.unlock`(20) / `session.unlock_ack`(21) 把被控端的 Windows 口令送到被控端，由宿主
在锁屏界面代输以解锁被控端锁屏会话。协议与宿主执行链（`host_runner.cpp` 的
`SetAsyncUnlockHandler` / `PerformUnlock`、`session_control_win.cpp` 的 `g_unlock_gate`）
早已存在；NYCD-471 补的是桌面主控端通道（FFI v1.36 / 事件 21 / 原生客户端会话层 / Dart 控制器与 UI）。

* **口令的传输与擦除**：口令只以 UTF-8 字节 + 显式长度进入 FFI（`nycdesk_unlock_send`），
  空 / >256 字节 / 内嵌 NUL / 非法 UTF-8 在 FFI 入口拒绝且不消耗尝试次数；**发送前必须 TLS**
  （`nycdesk_unlock_available` 与 `nycdesk_unlock_send` 对明文会话 fail-closed，包括
  `NYCDESK_ALLOW_PLAINTEXT=1` 开发路径）。原生侧拷贝后立刻清零，Dart 侧 `Uint8List` 在
  `finally` 清零；口令不进快照/事件/message/日志/文件/异常消息。Dart `String` 不可清零是
  如实记录的限制（输入框禁建议/纠错/自动填充，提交/取消即清空）。
* **P0 codec 擦除**：`protocol/schema/protocol.toml` 的 `unlock.password` 标记 `secret = true`，
  生成 codec 的 `DecodeUnlockEx` / `EncodeUnlock` 在**所有返回路径**用 `SecretFieldWipe` 擦除
  内层 `json::Value` 里的口令副本（`python protocol/codegen/secret_wipe_test.py` 守住）；宿主
  `peer_session.cpp` 的 unlock 分支再用 `UnlockWireWipe` 擦外层 root/body（含 decode 失败路径）。
* **发送路径**：`PeerSession::SendUnlock` 把 `protocol::Unlock` 编码后用 RAII guard 擦 body，
  并走 `channel_.SendSensitiveMessage`（不经 `SendPayload`/`SendQueue` —— `SendQueue` 会把
  payload 复制进队列且队列项析构不擦除，明文会留在队列内存里）。`MessageChannel` 对敏感帧
  在 `SendSome` 交出后立刻 `SecureZero` 已消费区间，`Close`/断链/析构时清零未写出的残留，
  扩容换块前先清零旧块；普通消息仍走 `SendMessage` 的零额外开销路径。unlock 是低频小消息，
  直发可接受。`phase_ != Active` 返回 `InvalidArgument`。
* **接收路径**：`IsUnlockAckJson` 解码 `unlock_ack`，`control_acks_received_++` 后交给
  `unlock_ack_handler_`（异常吞掉）；`client_runner` 只打 `unlock_ack seq=%u ok=%d error_code=%s`
  （不打 message、不打口令），再调 `UnlockClient::OnAck` 与 FFI 回调。老对端
  `VERSION_UNSUPPORTED` / `CAPABILITY_UNSUPPORTED` 翻译路径若 `unlock_control` 有在途请求，调
  `FailUnsupported` 合成一条失败 ack 并触发 `on_unlock_ack`，用户不必等 35 秒超时。
* **发送泵与超时**：会话循环每拍调 `ExpirePending(now_ms)`；`TakePending` 首次真正发出时记录
  `pending_since_ms` 与 `pending_seq_`，`MarkPending` 回退到待发队列时不重置起点；`SendUnlock`
  失败 → `MarkPending(std::move(request))`（口令随请求回退，不擦），成功 → 打 `unlock_sent seq=%u`
  并立刻 `SecureZeroString(&request.password)`。35 秒（宿主助手 30s + 5s 余量）到点清
  pending/awaiting 并擦口令，**不伪造 ack、不发事件**；之后迟到的 ack 因 seq 不匹配被忽略。
* **ack 白名单**：`UnlockClient::OnAck` 只接受 `awaiting_reply_ && ack.seq == pending_seq_`；
  `UNLOCK_WRONG_PASSWORD`→`WrongPassword`、`UNLOCK_NOT_LOCKED`→`NotLocked`、
  `UNLOCK_UNAVAILABLE`→`Unavailable`、`UNLOCK_DISABLED`→`Disabled`、
  `CAPABILITY_UNSUPPORTED`/`VERSION_UNSUPPORTED`→`Unsupported`，其余/未知→`Failed`；
  `ack.ok` 时恒为 `None`。`Reset`/析构擦 pending 口令并清零状态与 seq 水位（`next_seq_=1`）。
* **Dart 控制器（`RemoteUnlockController`）**：3 次上限 / 10 分钟窗口 / 35 秒超时 / 仅
  `lock_state=Locked` 才可发 / 服务真值只消费 NYCD-469 的 `unlock_service_state`（未知
  fail-closed，不依赖无生产者的 `session.start.unlock_available`）/ 只有 `unlock_send` 返回
  `NYCDESK_OK`（已入队）才消耗一次机会（本地校验失败、未 TLS、BUSY 都不消耗）/ 不自动重试、
  失败不自动重开对话框 / `lock_state` 按「seq 不重复」去重（宿主重启 seq=1 要接受，NYCD-322）/
  新会话与锁态变化（任一方向）重置次数 / 错误文案白名单每类都给下一步。FFI 事件 21 与
  `nycdesk_unlock_status` 快照是唯一真相，界面不乐观置位。
* **UI**：锁屏态才显示工具条 `sessionToolbarUnlock` 与面板「远程解锁」行（`controlPanelUnlock*`）；
  一次性口令对话框（`obscureText`、禁建议/纠错/自动填充、提交/取消即清空、失败不自动重开）；
  黑屏（`lock_share_state=Failed`）复用 `lockShareReasonText` 的说明。桌面不做「记住密码」，
  并与设置页本机的 `UnlockServiceControl`（「接受远程解锁请求」，走本机 `nycdesk_unlock_ctl.exe`）
  严格区分。
* 契约细节见 `docs/desktop-ffi-v1.md` §3.17 与 `docs/contracts.md` ①；FFI v1.36 / ABI
  `0x00010024` / 事件 21 / 120 个导出。

## 5.10 桌面端录像（NYCD-499，无协议变更）

主控端把远程桌面画面（stream 0）与摄像头播放画面（stream 1）在**解码前**旁路压缩帧，写成
单轨 H.264 MP4（不重编码、不含音频；不改协议、不改被控端）。旁路点在 `client_runner.cpp`
的 `TakeFrame(kDirectionHostToClient)` 循环里（进解码器之前）：完整 Annex-B + keyframe 位 +
stream_id 都在手上，与 Android `VideoFrameAssembler.CompleteFrame` 同构。

* **两路独立录制器**（`common/media/h264_recorder.{hpp,cpp}`，`session/recording_control.hpp`
  持有两路）：状态机 idle / waiting_keyframe / recording / finalizing / failed；有界队列 90 帧
  + 写线程；首帧必须是 wire keyframe 位 + 真实 IDR NAL；等关键帧每 500ms 发
  `keyframe_request(Recovery, frame_id=0, stream_id)`，5s 超时 → failed
  「未等到关键帧：请确认画面正在推流」；队列溢出/写入失败删 `.part` 并报中文原因；
  stop 幂等、停止即封装；录中分辨率/参数集变化保留已录部分并停（idle + message
  「分辨率已变化，已停止，请重新开始」）；摄像头进入 Stopped/Denied/Error 或从 Streaming
  切到其它状态时兜底收尾（重复 state=Streaming 的通知、Starting 都不误停），会话结束两路
  Shutdown 并有界等待写线程（最多 wait_ms，超时 detach 持有共享 Core 的写线程自行收尾）。
* **MP4 封装**（`common/media/mp4_muxer.{hpp,cpp}`）：自写单轨 muxer（仅标准库），
  `ftyp` + `mdat`（流式写、Finish 回填大小）+ `moov`（mvhd/trak/tkhd/mdia/mdhd/hdlr/minf/
  vmhd/dinf/dref/stbl：stsd avc1+avcC、stts、stss、stsc、stsz、stco）；样本为 4 字节
  大端长度前缀 AVCC（SPS/PPS 剥进 avcC）；宽高来自 SPS 解析（含 frame_cropping）；时间轴用
  本端单调时钟（timescale 1000、严格递增 ≥1ms/帧）。单 mdat 上限 4 GiB（AddSample 与 Finish
  同一公式拒绝，只写 32 位 stco，无 co64 死分支）。首样本 IDR/stss[0]=1/样本数一致/PTS 递增/
  时长>0 由 AddSample 校验与 BuildMoov 构造保证（单测逐项断言）；Finish 的 `VerifyFile` 自校验
  顶层盒子链（ftyp 开头、ftyp/mdat/moov 依次衔接且总长等于文件大小、moov 内含 avcC）后
  `.part` 不覆盖 rename 为 `NYCDesk-{screen,camera}-<epochMs>.mp4`；失败删除 `.part`。
* **FFI v1.37 / ABI `0x00010025` / 事件 22 `NYCDESK_EVENT_RECORDING_STATE` / 6 个导出**：
  `nycdesk_record_available/start/stop/status/message/path` + `NycdeskRecordingStatus`
  （`struct_size` 前缀；字段 `state` / `uint64_t frames` / `uint64_t bytes` / `uint64_t
  duration_ms`）。新会话/断开重置两路为 idle、path/message 清空并发全零事件 22；真实值一律读
  快照。契约细节见 `docs/desktop-ffi-v1.md` §3.18 与 `docs/contracts.md` ①（共 126 个导出）。
* **边界**：Linux 只做远程桌面录像（Linux 无摄像头画面通道，摄像头按钮由 UI 按「有画面」隐藏；
  native 的 kind=1 录制器两端同码且已测）。落盘目录由调用方传入（默认 `~/Videos/NYCDesk`）。

## 6. 视频画质的可观测面

从 `schema_rev 21`（历史引入）起 `session.stats` 追加了脏块指标（`dirty_block_count`、`dirty_area_ratio`、
`dirty_bbox_area_ratio`、`dirty_regions_count`、`dirty_motion_score`、`content_skip`、
`bytes_saved`）。它们**不参与编码决策**，只回答「这一帧发不发」「哪里在变」；不要把它们叫 ROI。
字段与判别规则以 `protocol/schema/protocol.toml` 的 `session.stats` 为准。

### 6.1 接收侧丢帧/丢弃的账本口径（2026-12-13）

接收计数只有**一本账**：`VideoReceiver` 按 `stream_id` 分槽（0 桌面 / 1 摄像头 / 2、3 预留），
外加一格「未归属」（未知流号、包头解析失败的包）。`stats()` 是**求和视图**，每次读时现算，
没有第二个存储 —— 于是「全量写一处、单路读另一处」这种漏搬在结构上不可能发生。

| 字段 | 唯一来源 | 谁读它 |
|---|---|---|
| `lost` | 该流的**序号跳空**（收到 12 号而上一帧是 9 号 → 丢 2；跳空 > 300 视为重新计数，不计） | 码率反馈 `feedback.lost_frames`、`video_rx lost=`，**都只读桌面流** |
| `late_dropped` | 组帧器的 `timeout + mismatch`（开始收但没收完：慢，不是丢） | 诊断行 |
| `superseded` | 组帧器的 `overflow`（在飞预算溢出，本端主动丢旧帧） | 诊断行 |
| `dropped_*` 四类 | 组帧器的四类计数，逐路照搬 | 诊断行 |
| `frames` / `bytes` / `keyframes` | 该流取出并交给解码器的整帧 | 码率反馈、`video_rx`、`video_progress` |

两条容易踩的口径：

- **序号基线按流**。帧号是每个编码器实例自己的单调序号（桌面与摄像头都从 0 起），
  共用一份基线会把两路交错读成跳空 —— 实测「摄像头 3 号之后收到桌面 50 号」会被记成丢 46 帧。
- **`video_rx lost=` 与 `feedback.lost_frames` 读的是桌面流，不是全量**。全量含摄像头与未归属流量，
  用它算丢包率会让开摄像头这件事本身看起来像链路变差。写断言时取哪一本账，要跟生产读的那一本一致
  （2026-12-13 之前这里写反过：`lost` 只写全量、生产读单路，于是丢帧恒 0 而单测读全量全绿）。

### 6.2 每一路视频流各自的 CSD 与 IDR（2026-12-14，NYCD-256）

「一条流能解出画面」= 解码器手上有参数集（CSD）+ 一颗 IDR。桌面与摄像头是**两个编码器、两条
参考链、两块解码器**，所以这条等式必须**每一路各成立一次**，任何一处共用都只对其中一路有效：

| 环节 | 桌面 | 摄像头 | 共用的后果 |
|---|---|---|---|
| 编码器 | `video_encoder` | `camera_encoder`（独立实例） | 码率/自适应互相拖累 |
| 按需 IDR 的账 | `request_idr_gated` 的状态 | `request_camera_idr_gated` 的状态 | 一颗给 A 要的 IDR 吃掉 B 的合并窗口 |
| IDR 请求的落点 | `stream_id=0` → 桌面编码器 | `stream_id=1` → 摄像头编码器 | 为摄像头要来的是一颗 1080p 桌面 IDR，摄像头照旧黑 |
| 参数集缓存 | 桌面解码器一份 | Android `SessionClient.cameraParameterSets` 一份 | 中途新建的解码器拿到对不上的 SPS/PPS |
| 限频窗口 | `keyframeResync` | Android `cameraKeyframeResync` | 两路请求互相压掉 |

宿主侧的分派点在 `SetKeyframeRequestHandler`：它按 `keyframe_request.stream_id` 选编码器，
`camera_keyframe_force` / `camera_keyframe_idr` 两行日志带 `stream=1`，与桌面的
`keyframe_force` / `keyframe_idr` 分开（`camera_tx` 行末尾的 `forced_idr=` / `gate_suppressed=`
是这一路的账）。新编码器建起来的那一拍**无条件**要一颗 IDR：主控端的解码器是新建的，
等下一个 GOP（摄像头 2 秒）期间屏幕上什么都没有。

判据见 `tests/native/viewport_ack_truth_test.cpp` 的 `camera_encoder_is_asked_for_its_own_idr`
与 `keyframe_request_stream1_reaches_camera_encoder`（按编码器输入几何分账，所以「桌面吃了这颗
IDR」不再是看不见的假绿），以及 Android 的 `SessionKeyframeReasonTest`。

## 7. 验收与当前证据

只看能在代码或报告里点到的结论；真机项按 `AGENTS.md` 由用户自己点。

| 能力 | 验证到哪一跳 | 证据 |
|---|---|---|
| 光标位置/可见性/形状三件套 | 原生单测 + 模拟机端到端 | `tests/native/cursor_channel_test.cpp` |
| 运行期回退（3 秒 → `cursor_fallback` → 再激活） | 模拟机（挂起宿主 4.5 秒） | 模拟机实测（挂起宿主 4.5 秒） |
| 形状缓存/LRU/重发 | 原生单测、Dart/Kotlin 单测 | `tests/native/cursor_channel_test.cpp`、`apps/desktop_ui/test/remote_cursor_test.dart`、`apps/android/app/src/test/java/com/nycdesk/app/view/CursorChannelTest.kt` |
| 文件传输诊断行 | 原生单测 + e2e 脚本 | `tests/native/file_transfer_test.cpp`、`tools/test/file-transfer-e2e.ps1` |
| 真机单指针/双屏/DPI | **DEFERRED**（本机不碰真机） | 由用户按原 COL-228 报告的步骤验（报告已随过期文档清理删除） |

旧版本里「运行期回退未实现」的段落已经删除：0.5.5 起 `cursor_fallback` 有消息号、有生产者、
有模拟机证据。没有证据的条目继续标 `DEFERRED`，不写成「已通过」。
