# 会话逻辑通道（视频 / 输入 / 光标 / 控制）

> 决策来源：用户 2026-11-30 定稿（"一个 Session，四个逻辑通道；光标不进视频编码"）。
> 本文是**协议级契约**，不是实现说明：后面所有实现按这里的口径验收，改口径必须先改本文。
>
> 实现状态记号：**[已实现]** 本条已在代码里并且有测量/单测；**[已设计]** 口径已定、代码未落。

## 1. 为什么需要「逻辑通道」

我们是一条 TLS/TCP 连接（不是 WebRTC），同一个 TCP 流上混着三类字节：

| 类别 | 典型大小 | 对延迟的容忍度 | 能不能丢 |
|---|---|---|---|
| 视频分片 | 1–2 KB / 片，关键帧 90–170 KB | 高（帧可以晚，不能错序） | 帧可以丢，分片不能丢顺序 |
| 输入（点击/按键/滚轮） | 60–160 B | **低**（>100ms 就"点不准"） | **不能丢** |
| 输入（鼠标移动） | 60–160 B | **极低**（要跟手） | 可以丢，只要保留最新 |
| 光标元数据 | 40–80 B（形状另计） | 极低 | 可以丢，保留最新 |

TCP 只有一条有序字节流，所以「通道」只能靠**逻辑隔离 + 发送顺序**实现。一条 120 KB 的关键帧
在 24 KB/s 的链路上要写 5 秒 —— 如果鼠标移动排在它后面，这 5 秒里光标一动不动。这不是带宽问题，
是**队头阻塞**问题。

## 2. 四个逻辑通道

1. **Video**：现有 `[u32 len][MediaHeader(20B) + 分片]`，一条帧 = 若干分片，末片带 EndOfFrame。
2. **Input.reliable**：点击按下/抬起、键盘、滚轮、文本。**可靠 + 有序**，一条都不能丢。
3. **Input.fast**：鼠标移动（绝对/相对）。**允许丢、只保留最新**。
4. **Cursor**：光标位置/可见性/形状/热点。**客户端本地合成**，视频帧里不再包含指针。
5. **Control**：会话状态（start/config/锁屏/统计）。今日仍在 JSON 消息里混着，
   显式标注通道是后续整理项（**不影响**本条验收）。

### 2.1 「只保留最新」在我们的传输上怎么实现

WebRTC 的 DataChannel 有 `maxRetransmits=0`，丢是**网络**丢的。我们没有不可靠传输，所以
"只保留最新"必须在**发送端**做，否则每个移动事件都会老实写进 TCP，弱网下就是自己堵自己：

* 发送端维护一个**单槽（slot）**：新的鼠标移动覆盖槽里的旧值，写出去时只取当前值；
* 每条消息带单调递增 `sequence`；接收端丢掉 `sequence` 小于已处理值的消息（防御重放与乱序）；
* 槽为空时不写任何字节 —— 「没有新位置」本身不该产生流量。

### 2.2 队头阻塞：视频写要能被小消息插队

* 视频按**固定上限分块写**（建议 8 KB），每块之间检查高优先级队列（input/cursor/control），
  有就**先写它们**，写完再继续下一块视频；
* 分块的边界不能破坏分片语义：一个分片（MediaHeader + payload）本身不可再切，
  8 KB 是"每写完这么多字节就让一次路"，不是"把一个分片切两半"。

### 2.3 周期性完整状态同步

* 每 1 秒（以及每次重连后）发一次**完整**的按键/鼠标按钮状态；
* 目的：丢消息后不要出现「鼠标一直按着」「Ctrl 卡住」；
* 与宿主已有的 stuck-key 看门狗（>2s 无 keyup 自行补）配合，不互相打架：
  客户端负责"重申状态"，宿主负责"兜底释放"。

### 2.4 文件传输的诊断行（日志口径）

文件传输**不是**上面四条逻辑通道之一：它走 `SendClass::File`，与视频共用同一条
「逐块让路」的字节流（§2.2）。所以它的瓶颈证据也只能从这条流上量 —— 传输一旦把回合周期
拖长，输入就排在后面；这正是 24 KB/s 链路那次归因要回答的问题。

每次传输结束（成功或失败都算）打**一行** `file_transfer_result`，宿主与客户端各打一次：

```
file_transfer_result send_ok=1 send_chunks=... send_bytes=... recv_ok=1 recv_files=...
recv_chunks=... recv_bytes=... recv_resumed=0 send_rounds=... send_pumps=...
send_busy_ms=... credit_rounds=... recv_accepts=... recv_write_ms=... recv_verify_ms=...
```

| 字段 | 含义 | 它封住哪条误判 |
|---|---|---|
| `send_rounds` | **有产出的** `Pump` 次数（`next_offset_` 真前进过的那几拍） | 「发送端一直在干活」——窗口耗尽/发送口满的拍不计数，`pumps - send_rounds` 才是空转；与 `credit_rounds` 对照读则是「一拍打满几轮信用」还是「一拍被打断」 |
| `send_pumps` | `Pump` 被调用总次数（= 会话循环跑多快） | 「每拍塞不满一个窗口」到底是节拍受限还是带宽受限 |
| `send_busy_ms` | `Pump` 内读盘 + 编码 + 入队的时间 | 「发送端是瓶颈」——与总时长比较即可排除 |
| `credit_rounds` | 收到多少条 `file_accept` | `send_bytes / credit_rounds` = 一轮往返实际搬了多少：RTT 受限还是带宽受限（2026-12-01 主因就出在这里：`sleep_for(1ms)` 实睡 15.6 ms） |
| `recv_accepts` | 接收端发出的信用条数 | 与 `credit_rounds` 不等 ⇒ 信用在路上排队或丢了，而不是发送端不领 |
| `recv_write_ms` | 落盘耗时（含杀毒实时扫描） | 「每块 flush 被扫」这类假设：与 `recv_verify_ms` 分开，才分得出该治磁盘还是治校验 |
| `recv_verify_ms` | 收尾整文件 sha256 耗时 | 同上；两列必须分开，合在一起就分不出瓶颈 |

七个数各封一条误判路径，缺一个就会让下一次归因重新走一遍弯路：这次实测（100 MB、回环）
宿主→客户端 8.26/8.59 MiB/s、客户端→宿主 10.58 MiB/s，就是靠 `credit_rounds` 与
`recv_write_ms`/`recv_verify_ms` 三列把 A/C 两条假设先证否的。

## 3. 光标通道

### 3.1 为什么光标不能进视频

指针是一个**纯合成元素**：位置/形状由被控端 OS 给出，像素只有 32×32。把它烘进视频的代价是：

* 移动鼠标 = 整帧变化 → 静止检测失效 → 30fps 照常编码（用户实测：只动鼠标就有 90–195 kbps）；
* 形状切换（箭头 ↔ I 形）要等一整帧才生效，弱网下慢半秒。

### 3.2 采集侧口径

* **WGC**：`IGraphicsCaptureSession2::put_IsCursorCaptureEnabled(0)`；拿不到 session2 的老系统
  如实报 `cursor_baked=false`（上层据此**不隐藏**本地光标，宁可多一个也不能一个都没有）。
* **GDI**：`cursor_baked=0`（现有的 `CaptureRequest::allow_cursor` 就是这条开关）。
* `session.start.cursor_baked` 的语义不变：它回答的是「这个后端会不会把指针画进帧」，
  在光标通道启用后必须为 `false`，否则客户端会画出**两个光标**。

### 3.3 消息口径（**[已实现]**，schema_rev 26，消息号 42/43/44）

三条消息在 `protocol/schema/protocol.toml` 的 `session` 通道里（`session.cursor` = 42、
`session.cursor_shape` = 43、`session.cursor_shape_request` = 44），生成物由
`python protocol/codegen/gen.py` 产出，没有一处手写结构体。

`sesssion.cursor`（高频，只带状态）：

| 字段 | 类型 | 说明 |
|---|---|---|
| `seq` | u32 | 单调递增（用于丢旧值） |
| `visible` | bool | 指针是否可见 |
| `x_norm` / `y_norm` | u32 | **视频帧坐标系**（0..10000，与 `session.input` 同一口径） |
| `shape_id` | u32 | 形状哈希；0 = 无形状 |
| `pts_us` | u64 | 被控端单调时钟的采集时刻（与视频帧的 `pts_us` 同一时钟） |
| `transform_version` | u32 | 这条坐标是在哪一版「视频几何」下算出来的（见 3.5） |
| `display_id` | u32 | 坐标所属的显示器（多屏时唯一化原点，见 3.6） |

`session.cursor_shape`（低频，形状变了才发）：

| 字段 | 类型 | 说明 |
|---|---|---|
| `shape_id` | u32 | 同上；内容哈希（像素 + 尺寸 + 热点），同形状不同实例复用同一个 id |
| `width` / `height` | u16 | 形状位图尺寸（**物理像素**，采集 DPI 下） |
| `hotspot_x` / `hotspot_y` | i16 | 热点，单位同样是物理像素（左上为原点） |
| `pixels` | bytes | BGRA，行优先，`width*height*4` |

`session.cursor_shape_request`（客户端 → 被控端，低频）：`shape_id`。两个用途：

1. **协商信号**：客户端支持光标通道时，`session.start` 之后发一条
   `shape_id = 0` 的请求。被控端收到后才调 `CaptureBackend::SetCursorBaking(false)`，
   成功才启用通道并在 `session.start` 的回发里改成 `cursor_baked=false`；
   老客户端一条都不发，被控端全程保持烘焙 —— 指针不会因为升级一端而消失。
   为什么用「一条空请求」当信号而不是新增一条能力消息：只加三条消息是这一批的硬约束，
   而 `shape_id=0` 在协议里本来就是非法的形状 id（0 = 无形状），不会与正常的缓存请求混淆。
2. **缓存淘汰**：形状被 LRU 淘汰后再遇到同一个 `shape_id`，请求把它拉回来（见 3.7）。

### 3.4 坐标口径

* 归一坐标以**被控端目标屏的完整矩形**为参照（0..10000，与 `session.input` 同一口径，
  不是显示器像素）：主控端拿到的位置与它正在显示的那张图是同一个坐标系，缩放/letterbox
  由主控端自己换算。为什么不用「视频帧」而是「目标屏」：被控端按可视区裁剪后
  （schema_rev 22）帧只代表桌面的一小块，而指针属于**整块屏**；用同一口径才有一份换算
  （`LetterboxFit.source` / Android `CursorChannel.placement()`），不会在裁剪时整体偏一段；
* 分辨率或缩放变化时，**立即**同步一次位置（不要把映射写死在客户端）；
* 判据：1920×1080 源、客户端 640 宽 letterbox 显示，点四角与中心，被控端收到的坐标误差 ≤ 2 px。

### 3.5 时间戳与几何版本：解决「光标先到、画面后到」

光标消息 40–80 B，视频帧 1–2 KB 一片、关键帧 90–170 KB。同一条 TCP 上，一帧视频要写很久，
**光标必然先到**。如果客户端拿到光标就立刻画在「当前显示的那一帧」上，画面一更新就会看到
指针在旧位置跳一下 —— 或者更糟：指针画在新帧上，但那是旧帧的坐标。

契约（两条，缺一不可）：

1. **时间戳对齐**：客户端把光标按 `pts_us` 排进「待显示」队列，只有当**正在显示的帧**的
   `pts_us >= cursor.pts_us` 时才把它画出来；帧比光标旧时保持上一个光标位置（宁可慢一帧，
   也不要画到错误的位置）。乱序到达（`pts_us` 回退）按 `seq` 丢掉旧值，与 Input.fast 同一条规则。
   实现口径：被控端视频是「帧号 × 帧间隔」的虚拟时间线，采样时取**最近一帧已产出的
   `pts_us`**（`CursorChannelSender::OnCursorSample` 的 `pts_us` 入参），所以正常情况下一到客户端
   就满足 `presented >= pts`，不需要额外等待；只有视频真的滞后时那条光标才等下一帧上屏
   （`CursorClient::OnFramePresented` / Android `VideoDecoder.onPresented`）。
2. **几何版本**：`transform_version` 在每次**视频几何变化**时 +1（分辨率缩放、letterbox 变化、
   换屏、DPI 变化、`--max-width` 生效/失效）。客户端丢弃 `transform_version` 与当前帧不一致的
   光标消息，并在下一帧到达后重新对齐；**不允许**把旧几何的归一坐标硬套到新几何上。

判据：人为在 24 KB/s 链路上拖窗口（视频帧严重滞后），光标相对画面内容的偏移 ≤ 1 帧；
几何版本不一致期间不出现「指针突然跳到画面角落」。

### 3.6 热点、DPI 与多显示器原点

* **热点**是「哪个像素算点击点」，必须在形状消息里给出：箭头热点在 (0,0)，I 形在中线，
  手型在食指指尖。缺了热点就只能把热点当 (0,0)，用户会看到「点哪儿偏一点」。
* **DPI 换算**：形状位图按采集时的物理像素上报；视频帧可能被 `--max-width` 缩放，
  客户端渲染时按 `帧宽 / 显示宽` 与自身的显示缩放各换算一次。热点随位图一起缩放
  （`hotspot_x * scale`），不能只缩图像不缩热点。
* **多显示器原点**：`x_norm/y_norm` 归一化到**该 `display_id` 的视频帧**，不是虚拟桌面坐标。
  屏间移动时被控端先发一条 `display_id` 变化的光标消息（此时 `visible` 允许短暂为 `false`），
  再切帧；客户端在 `display_id` 与当前帧不一致时不画光标。
  判据：双屏 1.5 倍缩放并排，跨屏拖动时指针不出现「穿屏瞬间跳到屏角」。

### 3.7 形状版本缓存与降级（**[已实现]**：缓存、协商期降级、运行期回退）

* **缓存**（已实现）：客户端按 `shape_id` 缓存形状位图，容量 32 个，LRU 淘汰；被淘汰后再次
  遇到同一个 `shape_id` 时发 `session.cursor_shape_request` 拉回来（否则用户会看到一个空光标）。
  被控端对同一个 `shape_id` 只发一次，除非收到请求（桌面壳 `CursorClient`、Android
  `CursorChannel` 各自的 LRU；被控端 `CursorChannelSender` 按内容哈希去重）。
  计数字段：被控端每秒打 `cursor_tx sent=… shapes=… dedup=… resend=… miss=…`，
  主控端打 `cursor_rx rows=… stale=… shapes=… invalid=… req=… x=… y=… baked=…`。
* **降级（硬要求：绝不出现双光标或无光标）**：
  1. **协商期（已实现）**：客户端不支持光标通道（`session.start` 之后一条
     `cursor_shape_request` 都不发）→ 被控端全程保持 `cursor_baked=true`（指针烘进视频），
     客户端**不隐藏**本地光标。这也是老客户端遇到新被控端时走的那条路。
     被控端只有在 `SetCursorBaking(false)` **返回 Ok** 之后才启用通道；WGC 拿不到
     `IGraphicsCaptureSession2` 时该调用返回 `NotSupported`，通道不启用、`cursor_baked`
     保持 `true` —— 这条路径 `docs/session-channels.md` 的验收里必须能复现。
  2. **运行期回退（已实现，schema_rev 27 / COL-228）**：被控端在通道启用后**3 秒没有新的
     `session.cursor` 上线**（或这一轮出现过发送失败）就切回烘焙，并发一条
     `session.cursor_fallback{baked, reason, last_seq, timestamp_us}`（原因只有两个：
     `IdleTimeout` / `SendFailed`）。主控端收到后按
     `baked` 决定画不画本地光标，并把 `< = last_seq` 的迟到光标一律当旧值丢掉。
     * 为什么被控端要发 **1 Hz 心跳**：静止桌面本来就不产生新状态，没有心跳时「静止」与
       「断了」在客户端和日志里完全一样，3 秒判据会每秒来回抖一次。心跳只有一条
       `session.cursor`（约 60 B/s），换来的是「空窗」这件事本身有意义。
     * 为什么 `baked` 必须由被控端说：只有它知道烘焙有没有真的切回来（WGC 拿不到
       `IGraphicsCaptureSession2` 时切不回来）。**没有采集后端**（激励图 / 纯回显）时它
       如实报 `baked=false`，主控端继续画本地光标 —— 报 `true` 的后果是「回退之后一个指针
       都没有」，比回退本身更糟。
     * 为什么原因码只有两个：`ShapeTimeout`（形状 1 秒没送到）/ `ChannelClosed`（会话或发送
       队列不再接受 cursor）/ `BackendRejected`（采集后端拒绝停止烘焙）**今天都没有生产者**
       —— 枚举里每多一个值，就多一条永远走不到的分支，读代码的人会以为「这种情况有人处理」。
       等采集后端真的能报「烘焙切不回来」、形状请求有了超时判据，再连同生产者与用例一起加。
     * 恢复：回退把通道置回未激活，主控端 1 秒后重新发 `cursor_shape_request{shape_id:0}`
       （协商信号）就能再激活，**一次回退不许把通道锁死**。
     * 实测（模拟机，挂起宿主 4.5 秒制造真空窗）：宿主 `cursor_fallback reason=IdleTimeout
       baked=0 last_seq=61 sent=1` → `cursor_channel active=1`；App `cursor_fallback
       reason=IdleTimeout baked=0 last_seq=61 enabled=1`，1 秒后 `cursor_rx` 从 `seq=62`
       继续（`rows/s=1.0`），单指针继续跟手。原文见 `reports/COL-228.md`。
  3. **互斥（已实现）**：`cursor_baked` 与光标通道互斥 —— 被控端把 `cursor_baked=false`
     写进回发的 `session.start`，客户端在收到它之前（`CursorClient::SetCursorBaked` 初值
     `true`）一个像素都不画；Android 侧同一判据在 `SessionClient` 的 START 处理里。
  4. **可来回切（已实现）**：回退之后可以被重新协商激活（见第 2 条的「恢复」），
     但两个方向都只有一个指针 —— 切换只改「指针由谁画」，不改「有几个指针」。

判据（第 5 节 7–10 条）：`cursor_baked=0` 时屏上只有一个指针、且它是**本地合成**的那个；
WGC 配成 `cursor_baked=1` 时本地一个像素都不画；断流 3 秒后必须看到一条
`cursor_fallback`，并且屏上**仍然只有一个**指针（回退后 `baked=false` 时是本地合成那颗，
`baked=true` 时是视频里那颗）。

## 4. 与视频画质的四条优化的关系

| 优化 | 依赖 | 关系 |
|---|---|---|
| 静止检测（无变化不发帧） | 无 | 光标通道的**前提条件**：指针不烘进视频，鼠标移动才真的不产生帧 |
| **脏区（dirty region）** | 静止检测的脏块 | 同一份脏块数据驱动"发不发"，并提供"哪里在变"的观测口径 |
| 文字保护 | 无 | 编码前的区域处理，与通道无关；开关按目标码率双阈值滞回 |

### 4.1 脏区指标（日志口径）

**名字不许再叫 ROI。** Media Foundation 的 H.264 MFT 没有逐区域 QP 接口
（`ICodecAPI` 只有 `AVEncVideoROIEnabled` 总开关，逐矩形 QP 表只在 D3D12 视频编码里存在），
我们算出来的东西**不参与编码决策**，只回答两件事：这一帧发不发、哪里在变。
写成 ROI 会让后来的人以为这里能给编码器划重点。

| 字段 | 含义 | 用法 |
|---|---|---|
| `dirty_block_count` | 判为脏的 16px 块数（格级 + 像素级复核新发现） | 「这一帧变了多少块」 |
| `edge_block_count` | **只由像素级复核**新发现的块数 | 与 `dirty_block_count` 相等 ⇒ 格级平均一个都没看见（细线/小字变色） |
| `dirty_area_ratio` | 脏块实际覆盖面积 / 整帧面积 | 「一成屏幕在动」比「一百个块」直观 |
| `dirty_bbox` / `dirty_bbox_area_ratio` | 脏区包围盒（16px 对齐）与它的面积比 | 判断「一块在动」还是「整屏在动」 |
| `dirty_regions_count` | 脏块的 8 邻域连通域数 | 「几处地方在动」 |
| `dirty_motion_score` | 脏块上变化幅度的加权平均 / 255 | 区分「擦了一下」与「整块换内容」 |

**包围盒失真**：两角各一小块脏，包围盒会盖住大半屏（`dirty_bbox_area_ratio` 远大于
`dirty_area_ratio`）。此时**不缩小**任何处理范围（今天没有下游会用它裁剪），而是按整帧报
`dirty_bbox_full_frame=1` 并打一行 `dirty_bbox full_frame=1 reason=scattered`，
让日志如实说明「这一帧是全画面路径」。判据：`dirty_regions_count >= 3` 且
`dirty_bbox_area_ratio > 3 x dirty_area_ratio`。

## 5. 验收（每条都要数字或截图，不接受"应该可以"）

1. 只移动鼠标 10 秒：发送字节数（改前 vs 改后，目标 < 2 KB）、光标跟手、**视频帧数为 0**。
2. 视频卡顿时光标仍可动：灌满视频写队列或 `--drop-video-frames`，光标延迟 < 50 ms。
3. 点击/滚轮/按键不丢：200 点击 + 200 滚轮，`input_rx` 计数与顺序完全一致；同时人为丢 30% 的 fast 消息，reliable 一条不少。
4. 光标形状：箭头/I 形/手型/等待/自定义各一张截图，切换不等视频帧。
5. 坐标正确：1920×1080 源 / 640 宽 letterbox，四角与中心误差 ≤ 2 px。
6. 断线恢复：拔网 3 秒后恢复，鼠标没有卡在按下状态（周期性状态同步生效）。
7. 时间戳对齐：24 KB/s 链路上拖窗口，光标相对画面内容的偏移 ≤ 1 帧；人为制造乱序，指针不跳回旧位置。
8. 几何版本：会话中改缩放/换屏，`transform_version` 变化期间不出现指针跳到画面角落；变化后 1 帧内对齐。
9. 热点与 DPI：箭头/I 形/手型三个形状各点一次，热点误差 ≤ 2 px；客户端 150% 缩放下同样 ≤ 2 px。
10. 降级：人为丢掉 100% 光标消息 1 秒 → 画面内光标重新出现、本地合成光标 100 ms 内消失，
    任一时刻屏上只有一个指针；降级后本次会话不再切回。

第 1–10 条的实现口径（2026-12-09，NYCD-201 落地这一批）：

| 条 | 状态 | 怎么验的 |
|---|---|---|
| 1（只动鼠标时视频帧为 0） | 部分：光标已移出视频 | 宿主 `--echo-only --cursor-synthetic` + 视频限速 3 fps 实测，见 `reports/NYCD-201.md` |
| 2（视频卡顿时光标仍可动） | 是 | 同上，`cursor_rx` 每秒条数与拖拽位移对得上 |
| 4（形状切换不等视频帧） | 单测 + 端到端各一次 | `cursor_channel_test`（被控端按内容哈希去重、resend 记账）、模拟机截图 |
| 5（四角与中心 ≤ 2 px） | 是 | `remote_cursor_test.dart` 与 `CursorChannelTest.kt` 的同一组四角用例 |
| 7（时间戳对齐） | 单测 | `CursorClient::OnFramePresented` 的对齐用例（pts 落后一帧时不画） |
| 8（几何版本） | 单测 | 几何变化才 +1；客户端丢弃版本不一致的坐标 |
| 9（热点与 DPI） | 单测 | 热点参与换算的用例（`hotspot * scale`） |
| 10（运行期回退） | 是（模拟机实测） | 挂起宿主 4.5 秒：宿主 `cursor_fallback reason=IdleTimeout baked=0 last_seq=61 sent=1`、App 同名一行 + `enabled=1`，随后 `cursor_channel active=1` 恢复、单指针继续跟手（`reports/COL-228.md`） |
