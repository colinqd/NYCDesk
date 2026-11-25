# 媒体通道接入规格（只读研究 · G4A 开工前置裁决）

- 执行者：media-researcher；日期：2026-11-25；范围：只读，仅写本文件。
- 目标：回答 team-lead 提出的 5 个未决问题，给出可执行的 Android 接入规格。
- 判据纪律：**以 schema 为准、以实际运行代码为准**；二者矛盾处显式标注，不臆测。

## 0. 五问结论速览

| # | 问题 | 一句话结论 |
|---|---|---|
| 1 | 媒体通道承载 | 复用 P2P 会话那**一条明文 TCP**（`transport::Channel`），与控制 JSON 混流 + 首字节判别；**没有**独立 UDP/DTLS 媒体通道。schema 的 `media_port_udp` / `use_udp=true` 是未落地残留。 |
| 2 | 媒体头与分片 | 20B 小端，字段是 `frame_id/frag_index/frag_total/timestamp_ms/stream_id/display_id`（**没有** `seq`/`payload_size`）；重组按 `frag_index` 归位、`frag_total` 收齐判定，**EndOfFrame 只由发送端写、接收端不读**。 |
| 3 | 加密状态 | `Encrypted`(bit3) 只在枚举/文档存在，**发送与接收代码都不碰它**；媒体帧是明文 Annex-B，**Android 不需要解密**。TLS 只保护信令连接，P2P 会话通道是明文 TCP。 |
| 4 | Android 最小路径 | **不新建连接**：在现有 `SessionClient` 同一 socket 上按首字节分流 → 解析 20B 头 → 按 `frag_total` 重组 → `MediaCodec` 直接输出到 `Surface`。无需 JNI/native。 |
| 5 | 被控端供帧 | `--echo-input` 只回显输入、**不供帧**；必须加 `--video`，再配 `--stimulus-bmp`（激励图）或真实捕获阶梯（WGC→DXGI→WGCWindow→GDI）。W↔W 五段的画面段就是 `smoke-video-e2e.ps1`。 |

---

## 1. 媒体通道承载：复用 P2P session 的同一条 TCP

**结论：媒体帧与控制消息走同一条连接、同一套 `[u32 LE 长度][载荷]` framing，按首字节判别；不是独立 UDP/DTLS 通道。**

### 证据

- 发送端签名直接把通道作为参数传入：`native/common/include/nycdesk/media/video_wire.hpp:39-41`
  `Status SendEncodedFrame(transport::Channel& channel, ...)`；实际写入是 `channel.SendMessage(span)`（`native/common/src/media/video_wire.cpp:85`）。
- 接收端从**同一个** `Channel` 轮询：`native/common/src/session/peer_session.cpp:91-100` 的 `channel_.PollMessage(&incoming_) → HandlePacket()`；`HandlePacket` 在 `:176-201` 用 `IsMedia()`（`:169-174`）分流——媒体包给 `VideoReceiver`（`:184-197`），JSON 给 `HandleJson()`（`:200`）。
- 首字节判别规则：`native/common/src/media/video_wire.cpp:38-42` —— `size >= 20 && bytes[0] != '{' && bytes[0] == protocol::kProtocolVersion`。控制 JSON 必以 `{` 开头；媒体包首字节是 version=2（`protocol_gen.hpp:19` `kProtocolVersion = 2`），两者互斥、O(1) 判别。
- 连接本体：host 接受一条 TCP 后直接 `MakeConnectedChannel`（`native/common/src/session/host_runner.cpp:248-249`）；client 用 `transport::Dial(endpoint, ...)` + `MakeMessageChannel`（`native/common/src/session/client_runner.cpp:510-513`），**没有 TLS wrapper**。日志口径也写死 `transport=tcp`（`client_runner.cpp:402`、`host_runner.cpp:278`）。
- framing 契约：`native/common/include/nycdesk/transport/channel.hpp:1-18`（单写者、`FrameReader` 处理半包/粘包）；`docs/contracts.md:26`「传输层不得解析控制协议语义（只搬字节）」；`docs/contracts.md:13` 把媒体包格式列为契约③。
- TLS 只在信令侧：`native/host/main.cpp:28-29,247-312` 的 `--via-signaling` + `--tls-pin`（TLS 1.3 + SPKI pin）；`reports/g4-w-w.md:63-64` 明确「本段走明文 TCP，TLS 未在本段启用」。
- **UDP 未落地**：`protocol/schema/protocol.toml:27` `media_port_udp = 24801`、`protocol/profiles.toml:28,41` `use_udp = true`、`native/common/include/nycdesk/media/interfaces.hpp:65` `use_udp{true}` 均为配置/常量；但 `native/win_media/media_engine.cpp:400` 明确写「`use_udp` 属于编码与传输，本交付不涉及，故不应用」。全仓库 grep `24801` 命中仅为常量、测试夹具与 signaling 测试候选；`DTLS` 仅出现在 Schannel 能力标志（`native/win_media/tls_schannel.cpp:62`、`tests/spike/tls_lib/schannel_client_tls13.cpp:73`），无任何媒体数据路径。**未找到** UDP socket / DTLS 媒体实现（已查 `native/common/src/transport/`、`native/common/src/session/`、`native/host/`、`native/peer/`、`native/win_media/`）。

> 裁决含义：Android 按**一条 TCP 连接**实现即可，不要为媒体另开 socket；`media_port_udp` 与 `use_udp` 是先验设计残留，长期是否落地需 lead 裁决（见 §7）。

---

## 2. 媒体头与分片：20B 小端 + 按 frag_total 收齐

### 2.1 20 字节头字段（以 schema 为准）

事实源 `protocol/schema/protocol.toml:441-457`（`[media.header] size = 20`，`:442`；`doc` 见 `:443`），生成物 `native/common/include/nycdesk/protocol_gen.hpp:965-979`（含 `static_assert(sizeof(MediaHeader) == kMediaHeaderSize)`，`:978`），序列化 `:1028-1060`（显式小端，`Unpack` 越界返回 false）。`protocol/README.md:56-73` §3 给出同一张表。

| offset | 字段 | 类型 | 语义（schema doc） | 实现口径 |
|---|---|---|---|---|
| 0 | `version` | u8 | 「包头版本，当前 1」（`protocol.toml:446`） | **实际写 `kProtocolVersion = 2`**（`video_wire.cpp:63`）；Android 判别须用 **2**，见 §7 存疑 |
| 1 | `kind` | u8 | 0=Video 1=Audio 2=Control（`protocol.toml:447`） | 发送端固定 Video（`video_wire.cpp:64`） |
| 2 | `flags` | u16 | bit0 Keyframe / bit1 EndOfFrame / bit2 Fec / bit3 Encrypted（`protocol.toml:448`） | 只写 bit0、bit1（`video_wire.cpp:65-72`）；Fec/Encrypted 恒 0 |
| 4 | `frame_id` | u32 | 帧序号，单调递增（`protocol.toml:449`） | 来自 `EncodedPacket.frame_id`（`host_runner.cpp:326`） |
| 8 | `frag_index` | u16 | 分片下标，从 0 开始（`protocol.toml:450`） | `index`（`video_wire.cpp:74`） |
| 10 | `frag_total` | u16 | 该帧分片总数（`protocol.toml:451`） | `total = ceil(size/1200)`（`video_wire.cpp:50-54,75`） |
| 12 | `timestamp_ms` | u32 | 采集时间戳（毫秒，单调时钟）（`protocol.toml:452`） | `packet.pts_us / 1000`（`host_runner.cpp:326`）；接收还原 `pts_us = timestamp_ms*1000`（`client_runner.cpp:342`） |
| 16 | `stream_id` | u8 | 多路流标识，0=默认（`protocol.toml:454`） | 0/1 → host→client，2 → client→host（`peer_session.cpp:300-307`） |
| 17 | `reserved` | u8 | 保留字节，必须写 0（`protocol.toml:455`） | 默认 0 |
| 18 | `display_id` | u16 | 显示器 ID，与 `start.display_id` 对齐，0=主屏（`protocol.toml:456`） | `config.display_id`（`host_runner.cpp:327`） |

> 注意 team-lead 提问里的 `seq` / `payload_size` **不是 schema 字段**：对应物是 `frame_id` 与 `frag_index/frag_total`；载荷长度由外层 `[u32 LE]` framing 给出（`Framing.kt:4-12`）。schema_rev 3 才把头从 16B 扩到 20B 并新增 `stream_id/reserved/display_id`（`protocol/README.md:149`）。

### 2.2 分片与重组

- 切片常量 `kMaxFragmentPayload = 1200`（`protocol_gen.hpp:27`；`protocol.toml:33`）；每片线上长度 = 20 + ≤1200 = ≤1220B，远小于 `max_message_bytes = 1,048,576`（`protocol.toml:55`、`protocol_gen.hpp:28`）。
- 发送：`native/common/src/media/video_wire.cpp:44-95` —— 逐片写头（`:62-77`）、`PackMediaHeader`（`:79-81`）、`channel.SendMessage`（`:85`），Busy 做 5 次 × 1ms 有限重试（`:19-22,86-89`）；关键帧置 bit0、末片置 bit1（`:65-72`）。
- 接收：`native/common/src/media/video_wire.cpp:99-121` 解包后交 `FrameAssembler::OnPacket`；`native/common/src/frame_assembler.cpp:85-175`：
  - 按 `frag_index` 归位（`:141-143`），重复分片幂等（`:133-139`）；
  - `frag_total` 不一致 → `Dropped{TotalMismatch}` 并请求关键帧（`:125-130`）；
  - 超时 120ms（`frame_assembler.hpp:30`）、`frame_gap_drop = 2`（`:29`）、`max_fragments` 在媒体路径放大到 **2048 ≈ 2.4MB**（`video_wire.cpp:24-34`），否则 1080p 首个 IDR 会被判 Overflow（证据 `reports/stage-p1-media-e2e.md:285-289`）。
- **EndOfFrame 判定（关键）**：完成条件是 `received == frag_total`（`frame_assembler.cpp:145-151`），收齐后按 `frag_index` 顺序拼接、置 `Complete`（`:153-174`）。`EndOfFrame` 位**只由发送端在末片设置**（`video_wire.cpp:69-71`），接收端 `FrameAssembler` 只读取 Keyframe（`frame_assembler.cpp:10-14`），**完全不读 EndOfFrame**。
  → Android 必须以「同一 `frame_id` 收齐 `frag_total` 个不同 `frag_index`」为成帧条件；**不要**用 EndOfFrame 判定完成（乱序时末片可能先到）。
- `VideoReceiver::TakeFrame` 回填的 header 是**完成那一片的 header**（`video_wire.cpp:111-112,132`），故 `timestamp_ms`/`display_id` 取末到达片的值。

---

## 3. 加密状态：bit3 未启用，媒体帧为明文 Annex-B

**结论：Android 不需要解密。**

- 枚举定义 `MediaFlags = [Keyframe, EndOfFrame, Fec, Encrypted]`（`protocol/schema/protocol.toml:70`；`protocol_gen.hpp:243` `Encrypted = 3`，`:255-256,267` 名称映射）。
- 全仓库 grep `Encrypted` 的命中**仅**：schema、`protocol/README.md:62`、`DOC/plan/P0-implementation-tasks.md:52`、`coord/status.md:879`、`DOC/STATUS.md:61`、C++ 生成枚举、Dart/Go 生成枚举。**没有任何发送/接收业务代码设置或检查该位**。
- 发送端：`video_wire.cpp:62-72` 只 `flags |= Keyframe` 与 `flags |= EndOfFrame`；`Fec`/`Encrypted` 恒 0。
- 接收端：`frame_assembler.cpp:10-14` 的 `IsKeyframe()` 是唯一的 flags 消费者。
- 加密只在**信令连接**：`native/host/main.cpp:247-312`（TLS 1.3 + SPKI pin）、Android `net/SignalingClient.kt` + `net/TlsPin.kt`（`apps/android/README.md:10-12`）；P2P 会话通道是明文 TCP（§1 证据）。
- 载荷内容：Windows Media Foundation 软件 H.264 MFT（`native/win_media/encoder_mf.cpp:1,59,117-118,187` `MFVideoFormat_H264`），输出 Annex-B（SPS/PPS 带内，`:11`）；接收端直接把拼好的字节喂解码器（`client_runner.cpp:340-343`）。**未见任何 per-frame 加/解密调用**（已查 `native/common/src/crypto/`、`native/common/src/media/`、`native/win_media/`、`native/peer/`）。

---

## 4. Android 画面解码最小可行路径（不改 native）

### 4.1 现状与关键判断

- 工程是**纯 Kotlin 原生 View、不加载 native 库、不做 JNI**（`apps/android/README.md:6`）；画面当前显式 PARTIAL（`README.md:18-19`；`MainActivity.kt:227-237,511-512`）。
- 已具备：信令 TLS 1.3 + pin（`README.md:10-12`）→ `ping/lookup` 拿候选（`:13`）→ `SessionClient` 明文 TCP `[u32 LE][JSON]` 发输入 + echo 回环（`:14-17`；`SessionClient.kt:16-22,41-49`；`Framing.kt:42-73`）。
- **不需要新建独立媒体连接**：媒体与 echo 在同一 socket（§1）。但现有 `SessionClient.readEcho()`（`SessionClient.kt:70-82`）把每个完整帧当 UTF-8 JSON 字符串；媒体包首字节 0x02 不是 `{`，必须在 `FrameReader.feed()` 输出后加首字节判别，分流到媒体重组器与 JSON echo（对齐 `video_wire.cpp:38-42`）。
- **不需要 Android 发"订阅/请求视频"消息**：当前 host 是主动推流（`host_runner.cpp:349-439` 的 `pump_video` 无条件按帧率发，只要开了 `--video`）。

### 4.2 消息序列

1. `SignalingClient.connect()` → TCP + TLS 1.3 + CA 链 + 叶子 SPKI pin（`apps/android/README.md:10-12`；`MainActivity.kt:460-462`）。
2. `ping()` → `lookup(code)` → `lookup_reply.candidates`（`README.md:13`；`MainActivity.kt:462-466`）。
3. `SessionClient(candidate.addr, candidate.port).connect()`（`MainActivity.kt:468-469`）—— **这条 socket 同时承载输入与媒体**。
4. 被控端以 `--video` 启动后主动推帧（§5）；Android 无需额外握手请求画面。
5. 读循环：`FrameReader.feed()` → 逐帧首字节判别 → `{` = JSON echo；`== 2` = 媒体包。
6. 媒体包：解 20B 小端头 → 只消费 `stream_id ∈ {0,1}`（host→client，`peer_session.cpp:300-303`）→ 按 `frame_id` 分组、`frag_index` 归位、`frag_total` 收齐重组（**不等 EndOfFrame**）。
7. 解码：`MediaCodec.createDecoderByType("video/avc")`（当前 host 固定 H.264，`encoder_mf.cpp:117-118,187`；H.265 仅 profile 偏好，尚未落地）→ `MediaFormat` 设 MIME + 宽高 → `configure(format, surface, null, 0)` **直接输出 Surface**（最省路径，避免 ImageReader/YUV 回拷）→ `queueInputBuffer(idx, 0, size, timestamp_ms * 1000L, 0)` → `dequeueOutputBuffer` → `releaseOutputBuffer(idx, true)` 上屏。Surface 取自 `SurfaceView.holder.surface` 或 `TextureView.surfaceTexture`。
8. 完整 Annex-B 整帧直接喂入（SPS/PPS 在 IDR 带内，`encoder_mf.cpp:11`）；Keyframe 位可选映射为 `BUFFER_FLAG_KEY_FRAME`，但 MediaCodec 从码流自行识别即可。
9. 收满/超时丢弃策略对齐 native：120ms 重组超时（`frame_assembler.hpp:30`）、跳帧 >2 请求关键帧（`:29`）——但注意 §7 的关键帧请求未接线。

### 4.3 需要对齐的 schema 字段（逐项）

| Android 侧 | 对齐对象 | 证据 |
|---|---|---|
| 判别首字节 `0x02` | `kProtocolVersion = 2` | `protocol_gen.hpp:19`；`video_wire.cpp:41` |
| 20B 小端解包 | `MediaHeader` / `UnpackMediaHeader` | `protocol.toml:441-457`；`protocol_gen.hpp:1045-1060` |
| 分片归位/成帧 | `frag_index`/`frag_total` | `frame_assembler.cpp:141-151` |
| PTS | `timestamp_ms * 1000`（us） | `client_runner.cpp:342` |
| 流过滤 | `stream_id 0/1 = host→client` | `peer_session.cpp:300-303` |
| 显示器 | `display_id 0 = 主屏` | `protocol.toml:456` |
| 关键帧提示 | `flags & 0x01` | `protocol.toml:448`；`frame_assembler.cpp:10-14` |

---

## 5. 当前被控端能否供帧

**结论：能，但 `--echo-input` 不供帧；必须加 `--video`。**

- `--echo-input` 语义：收到 Input 解码后再编码回发并打印 `input_rx`（`native/host/main.cpp:56,136-140`；实现 `host_runner.cpp:452-479`），只验证输入闭环，不产生视频。
- 真实供帧参数（`native/host/main.cpp:61-67` usage，`:160-191` 解析）：
  - `--video`：打开视频发送（`main.cpp:160-163` → `config.video`，`host_runner.cpp:150`）。
  - `--stimulus-bmp <path>`：用一张 BMP 每帧复用，**不需要真实桌面捕获**（`host_runner.cpp:150-158,368-372`；`reports/stage-p1-media-e2e.md:245-246`）。
  - 不带 stimulus 则走 `CaptureBackend` 阶梯 `WgcDisplay → DxgiDuplication → WgcWindow → GdiDesktop`（`host_runner.cpp:163-191`），`--capture <wgc|dxgi|gdi>` 强制（`main.cpp:184-191`），`--display <id>`（`main.cpp:180-183`）。
  - `--fps`（默认30）、`--bitrate`（默认8000kbps）、`--frames`（0=不限）（`main.cpp:62-64`）。
- 经信令注册还要：`--via-signaling <addr:port> --tls-pin <hex>`（`main.cpp:192-312`）与 `--advertise <本机 LAN IP>`（`main.cpp:283-292`，通配监听时必填）。
- **W↔W 五段 e2e 的画面验证方式**（`reports/g4-w-w.md:17-22`）：连接段 `nycdesk_peer --both 3210`（同进程自连回环 + 输入 echo，`native/peer/main.cpp:1-7,55-56,100`）；画面段 `tools/test/smoke-video-e2e.ps1` 10/10 PASS（PSNR-Y 56.11 dB、dropped=0、非黑占比=1）。脚本实参：`host --listen 127.0.0.1:0 --print-port --video --fps 30 --bitrate 8000 --frames 60 --stimulus-bmp pattern.bmp`（`smoke-video-e2e.ps1:70-78`），`client --frames 60 --save-frame rx.bmp --reference-bmp pattern.bmp`（`:120-126`），断言 `frames>=55 / SSIM>=0.9 / PSNR>=35 / dropped<=5`（`:172-186`）。
- 对 Android HIL 的可用被控端命令（本研究的建议，非已验证命令）：
  `nycdesk_host --listen 0.0.0.0:47777 --print-port --video --fps 30 --bitrate 8000 --stimulus-bmp <pattern.bmp> --via-signaling <ip:3000> --tls-pin <hex> --advertise <LAN IP>`

---

## 6. 给 android-agent 的接入规格（可执行清单）

1. **连接**：复用现有 `SessionClient`（`net/SessionClient.kt`）的**同一条明文 TCP**，不要新建媒体 socket、不要启用 UDP/DTLS。连接来源仍是 `lookup_reply.candidates`。
2. **分流改造**：在 `FrameReader.feed()`（`net/Framing.kt:49-66`）产出完整帧后，按 `frame[0]` 分流：`== '{'`(0x7B) → 现有 echo JSON；`== 0x02` → 媒体包。**不要**把媒体包当 UTF-8 字符串解析（会破坏 echo 逻辑）。
3. **新组件（纯 Kotlin）**：`VideoFrameAssembler`，按 `frame_id` 维护当前帧的 `frag_total` 与 `frag_index` 位图；成帧条件 = 收齐 `frag_total`；超时 120ms 丢弃；`frag_total` 突变丢弃并重置。建议只在 `stream_id ∈ {0,1}` 上收。
4. **头解析（20B 小端）**：`version@0, kind@1, flags@2(u16), frame_id@4(u32), frag_index@8(u16), frag_total@10(u16), timestamp_ms@12(u32), stream_id@16, reserved@17, display_id@18(u16)`。复用/对齐 `protocol/schema/protocol.toml:445-457`。载荷 = `frame.copyOfRange(20, frame.size)`。
5. **解码上屏**：`MediaCodec` + `SurfaceView`（或 `TextureView`）；`video/avc`；整帧 Annex-B 入 `queueInputBuffer`；PTS = `timestamp_ms*1000L`；`releaseOutputBuffer(idx, true)`。解码线程与 UI 分离（沿用现有 `inputExecutor` 模式或新建单线程）。
6. **不需要**：JNI/native 库、独立媒体连接、逐帧解密、向 host 发送"订阅视频"消息。
7. **验证口径**：本机 host 用 `--video --stimulus-bmp <pattern.bmp> --frames 60`，Android 对拼接后的帧做非黑/图案比对（对齐 `smoke-video-e2e.ps1:172-186` 的 SSIM/PSNR 思想）；如无 Kotlin 图像比对库，至少断言"收到 ≥N 个完整帧且解码无 error"。
8. **如实标注**：在画面真正上屏前保持 PARTIAL 文案（`MainActivity.kt:511-512`），不要伪造成功（`apps/android/README.md:67`）。

---

## 7. 仍存疑 / 需 lead 裁决

1. **`version` 字段口径矛盾**：schema doc 写「当前 1」（`protocol.toml:446`），实际发送写 `kProtocolVersion = 2`（`video_wire.cpp:63`、`protocol_gen.hpp:19`）。本规格按 **2** 实现判别；是否修 schema doc 需 lead 裁决（改 schema 会触发生成物 + 门禁）。
2. **UDP/DTLS 长期方向**：`media_port_udp=24801`、`use_udp=true`（`protocol.toml:27`、`profiles.toml:28,41`）与"实际走 TCP"矛盾；`media_engine.cpp:400` 明确未应用 `use_udp`。当前按 TCP 实现无阻塞，但如果将来切 UDP/DTLS，Android 媒体分流与连接层都要重做。**需裁决是否正式废弃这些残留常量**。
3. **`Encrypted` 是否启用**：当前明文，Android 不解密；若将来启用 bit3，须走 schema → 生成 → 三端门禁的完整变更流程，不能只在 Android 加解密。
4. **`keyframe_request` 未接线**：消息已定义在 `protocol.toml:211-220` 且有生成编解码（`protocol_codec_gen.hpp:885-931`），但 `PeerSession::HandleJson`（`peer_session.cpp:203-262`）**没有对应分支**，`FrameAssembler::PollKeyframeRequest`（`frame_assembler.cpp:198-205`）在 runner 中**无调用点**（grep 仅见定义）。Android 发它会被计入 `dropped_messages_`。**需裁决是否在 native 侧接线**，否则 Android 只能靠 120ms 超时丢弃 + 等下一个 IDR 恢复。
5. **SRP-6a 是否强制**：host `--require-code` 是可选开关（`main.cpp:149-156,253-273`）；Android 当前只靠 signaling `lookup` 配对码拿到 candidate，P2P 连接本身不做 SRP（`MainActivity.kt:460-469`）。`coord/status.md:879` 与 `DOC/STATUS.md:61` 均列为待裁决。
6. **被控端 candidate 必须是 LAN IP**：host 在 `--listen 0.0.0.0` 时必须 `--advertise <可达 IP>`（`main.cpp:283-292`），否则手机连回自身（`coord/status.md:879` 同款问题）。
7. **编码格式**：当前 Windows 编码器固定 H.264（`encoder_mf.cpp:117-118,187`），而 profile `codec_pref` office/cad 分别偏好 h264/h265（`protocol/README.md:93`）。Android 先用 `video/avc` 即可，H.265 属未落地能力；是否要求 Android 同时支持 `video/hevc` 需裁决。
8. **重组超时在 WiFi 下是否够**：native 用 120ms（`frame_assembler.hpp:30`），对 LAN/WiFi RTT 偏紧；Android 照搬还是放宽需实测后裁决。
9. **FFI 侧画面仍是 DEFERRED**：`docs/desktop-ffi-v1.md:296`「双向视频流 / 逐帧落纹理 DEFERRED」；本研究的 Android 路径不依赖 FFI，绕开该缺口，但 Windows 桌面端纹理上屏是另一条轨（task #11）。

---

## 8. 查过但未找到的目标（诚实边界）

- **未找到**独立 UDP 媒体 socket / DTLS 媒体通道实现：已查 `native/common/src/transport/`、`native/common/src/session/`、`native/host/`、`native/peer/`、`native/win_media/`；仅有常量、配置与 signaling 候选里的 `proto:"udp"` 测试夹具。
- **未找到**任何对 `MediaFlags::Encrypted` 的读/写业务代码：已查 `native/` 全目录 grep。
- **未找到** `keyframe_request` 的 native runner 处理/调用点：已查 `native/common/src/session/` 与 `native/common/src/frame_assembler.cpp`。
- `docs/desktop-ffi-v1.md` 不含媒体承载/分片细节（它是 FFI ABI 契约），只登记画面 DEFERRED（`:296`）；承载事实源仍是 `protocol/schema/protocol.toml` + `native/common/src/media/video_wire.cpp`。
