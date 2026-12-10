# 远端麦克风（schema_rev 24，NYCD-154）

> 一句话：被控端采集本机麦克风 → AAC-LC → 一条**自己的媒体流**送到主控端 → 抖动缓冲后播放。
> 它与桌面视频、摄像头**互不依赖**：任何一条单独开、单独关都不影响另外两条。

## 1. 为什么是"第三个媒体源"而不是挂在视频或摄像头上

- **同意开关必须分开**：用户要能只开麦克风（说话）不开摄像头（不露脸），也能反过来。
  合成一个"允许媒体设备"就把这两种最常见的组合绑死了。
- **排程与丢包策略不同**：音频一帧 21 ms、丢了要补静音；视频一帧 33 ms、丢了等关键帧。
- **"只开音频不开视频"在共用流里做不到**：`session.start` / 视频编码器那一路是桌面的语义。

## 2. 协议（只改 `protocol/schema/*.toml`，生成物一律由 `gen.py` 产出）

| 消息 | id | 方向 | 说明 |
|---|---|---|---|
| `session.audio_list` | 38 | server→client | 设备表 + `allowed`（本机是否已 `--allow-audio`） |
| `session.audio_start` | 39 | client→server | 请求开；`audio_id` 空 = 系统默认设备；`kbps` 缺省 64，被控端夹到 32..128 |
| `session.audio_stop` | 40 | both | 停；`audio_id` 必填，原因字段是 `detail`（**不能叫 reason**，那会被当成 BYE） |
| `session.audio_state` | 41 | server→client | 状态 + 实测参数 + **ASC**；拒绝与失败也走这条，绝不静默 |

错误码（`errors.toml`，id 32–34）：
`AUDIO_NO_DEVICE`（没设备/指定 id 不在/推流中设备消失，不可重试）、`AUDIO_BUSY`（被独占占用，
可重试）、`AUDIO_DENIED`（被控端未授权，**不是链路故障、不可重试**）。

### 2.1 媒体包头与流号

音频走 `MediaHeader.kind = 1`（`MediaKind::Audio`，schema 里早就定义了，本轮才有生产者）、
`stream_id = 3`。`stream_id` 的空间是同一条 TCP 上的两个方向共用的：0 = 桌面、1 = 摄像头、
**2 = client→host**，所以音频取 3。

每帧的 `seq / ts / 时长` 都在 20 字节包头里：`frame_id`（序号）、`timestamp_ms`（时间戳）、
`duration_ms`（offset 17，schema_rev 24 由 `reserved` 改名）。**字节数与偏移都没变**，
老写者（恒写 0）与老读者（当保留字节忽略）都不受影响。

### 2.2 两条判别键上的坑（实测踩过，这里是结论）

生成器对**空字符串字段直接省略该键**，所以判别键只能选"恒写出"的**数值**字段：

- `audio_state` 的判别键是 `sample_rate`，**不是** `audio_id`。设备未定时（denied / 无设备）
  没有 id 可报，用 `audio_id` 判会让「对方没允许开麦克风」这条最该被看到的状态在线上消失
  （第一版就是这样：宿主发了 denied，客户端一个都不认）。
- `AudioStreamState` 与 `CameraStreamState` 的 wire 名**相同**（两条流描述的是同一件事），
  所以 `IsCameraStateJson` 必须显式排除带 `sample_rate` / `audio_id` 的消息，否则麦克风的
  状态会被画成「摄像头被拒绝」。
- `audio_start` 的 `audio_id` 为空时这个键不存在，判据是 `kbps`；`audio_stop` 的判据是
  「有 `audio_id`、没有 `kbps`」。两条互斥，且都不与 `camera_*` 相交。

## 3. 采集（Windows：WASAPI 共享模式）

- 共享模式而不是独占：不把用户的会议软件踢掉 —— 而远程协助最常见的现场恰恰是用户正在开会。
- `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`：把 48 kHz / 16 bit / 单声道 的格式转换交给音频引擎，
  平台层不做一条"只有这条路会用"的重采样。设备是 44.1k / 立体声时也照样能开。
- 10 ms 一块（480 样本），采集在**独立线程**里跑（事件驱动 → 环形缓冲），主循环 `Acquire`
  取走；取不到是 `NotFound`，不是错误。
- **设备在推流中消失**（拔掉 / 驱动重置 / 被禁用）：`GetBuffer` / `GetNextPacketSize` 返回
  `AUDCLNT_E_DEVICE_INVALIDATED` 时置 `device_lost`，会话层立刻转
  `state=Error + AUDIO_NO_DEVICE` 并释放设备。**绝不**用持续交静音续命 —— 对端只会看到
  "一直很安静"，麦克风早就没了。
- Linux：`native/linux_media/audio_backend_linux.cpp` 如实 `NotSupported`（PulseAudio/PipeWire
  未接），宿主打印 `audio_backend ok=0 reason=NotSupported`，会话层回
  「this platform build has no audio capture backend」。

## 4. 编码（Media Foundation 的 AAC Encoder MFT）

- **AAC-LC，64 kbps 单声道**（可请求 32..128，被控端夹取并如实回报）。
- 交付形态：**raw AAC 帧 + AudioSpecificConfig（ASC）**，不是 ADTS。
  ASC 是流的属性（随 `audio_state.asc` 发一次，base64），Android 的 `csd-0` 就是它；
  ADTS 每帧多 7 字节头，且各家解码器对 sync/CRC 的容错不同。
- 一帧 1024 样本（48 kHz 下 21.333 ms）。每帧的 `duration_ms` 由**累计取整差分**算出
  （21,21,22,…，见 `media/audio_timing.hpp`），所以 10 分钟的累计误差是 0 —— 按"每帧 21ms"
  写一分钟就会快 1 秒。
- 不引入第三方库：MF 的 MFT 是 Windows 自带的；Android 侧 MediaCodec 也是系统自带的。

## 5. 排程：音频有自己的道（`SendClass::Audio`）

`SendQueue` 的优先级从「输入 > 文件 > 视频」变成「**输入 > 音频** > 文件 > 视频」：

- 音频排在 `File` 之前：一条 21 ms 的音频帧排在 512 KB 的文件块后面就是几秒钟静音；
- 音频排在 `Reliable` 之后：输入一条几十字节，晚 100 ms 用户就点不准；
- **不复用 BULK**：复用会把音频的排队延迟算进文件的账本里，而"丢一帧音频"与"丢一个文件块"
  要分开报。`SendQueueStats.audio` 是独立的一项。
- 音频队列上限（256 KB ≈ 32 秒）是**安全阀**而不是"能排多久"：满了返回 `Busy` 让调用方
  丢帧，不无声地把队列撑到恢复后一股脑涌出 30 秒前的语音。
- `pump_audio()` 每一拍都跑，**不看桌面这一拍有没有帧**（与摄像头的"桌面优先"相反）：
  视频静止跳帧时音频必须照常出声。

## 6. 主控端（Android）

链路：网络读线程 → `AudioPlayer.push`（只投递）→ 音频线程 MediaCodec 解码 →
`AudioJitterBuffer` → AudioTrack（MODE_STREAM）。

- 抖动缓冲：目标 80 ms（区间 60–120），低于 60 ms 补静音、高于 120 ms 丢最旧的帧。
  **补静音而不是把后一帧提前**：提前播就是音调抖动，比静音难听得多。
- 可观测：`jitterMs / framesPlayed / silenceFrames / gapsSkipped / lateDropped / overflowDropped`。
- UI：底栏第 4 枚「声音」（一级入口，与键盘/文件同级），三态标签
  `声音` / `声音…` / `声音 48/s`；未授权时给可执行文案
  「对方未允许打开麦克风」（宿主没拿到 `--allow-audio`；桌面壳里它恒给，见
  `docs/desktop-settings.md` §2.2）。
- 界面状态**只由被控端的 `audio_state` 推进**：点开关只发请求并把状态置成「正在开」，
  真正的「已开」要等对端说 `streaming` —— 否则「对方没允许」会被抢先画成「已开」。
- 只开音频不开视频是正常路径：音频不经过 `session.start` 与视频解码器；`session.start`
  没发也能收音频（`host_audio_only_audio_works_without_video` 在真会话里钉住了这一条）。

## 7. 三条媒体源的独立性：证据在哪儿

`tests/native/host_audio_test.cpp`（ctest `host_audio`）跑**真 RunHost**、读**线上字节**：

| 用例 | 断言 | 怎么让它红过（实测输出） |
|---|---|---|
| `host_audio_only_audio_works_without_video` | 只开音频：音频包 ≈48/秒、视频包 = 0、拿到 ASC、时序健康 | 把 `pump_audio` 改成空操作 → `audio_packets=0`、`rate=0` |
| `host_audio_video_does_not_disturb_audio_timing` | 开视频后音频速率 ≥ 无视频的 80%，且序号连续/时长 21–22/时间戳不跳空 | 同上（音频 0 包/秒） |
| `host_audio_stop_keeps_video_flowing` | 关音频后视频速率 ≥ 之前的 80%，且不再有音频包 | 让 audio_stop 顺带 `video_done = true` → 关后视频 **0 包/秒**（之前 10） |
| `host_audio_denied_without_allow_audio_and_not_retried` | 未授权：`allowed=false`、一条 `AUDIO_DENIED`、**0 个音频包**、宿主不重试 | 让 `AudioSession::Start` 忽略 `allowed` → `AUDIO_DENIED` 变 0 条、后端被枚举/打开 |
| `audio_session_device_lost_...`（单测） | 设备消失 → `Error{AUDIO_NO_DEVICE}` 一次、之后 `Acquire=NotFound`、不再交数据 | 让 `TakeDeviceLost` 恒返回 false → 状态停在 streaming |
| `send_queue_audio_lane_...`（单测） | 一轮发送顺序 R → A → F → V；音频满只返回 Busy，不挡视频 | 把音频段放到 File 之后 → 顺序断言红 |

## 8. 怎么开

```
# 被控端（宿主 CLI 默认**拒绝**）
nycdesk_host.exe --allow-audio                 # 真实麦克风
nycdesk_host.exe --allow-audio --audio-synthetic  # 没有声卡的机器/CI（合成 440 Hz）
```
与 `--allow-camera` / `--allow-input` 同级、互不牵连。宿主 CLI 仍然不给就拒绝；
但**产品路径上桌面壳恒定给这三个参数**（用户 2026-12-10，COL-249：被控端默认授权，
界面上没有开关）。反方向的开关只有测试/取证的 `--deny-media`（摄像头 + 麦克风一起拒）与
`--no-input`（键鼠），见 `docs/desktop-settings.md` §2.2。

## 9. 边界与未验证

- **真机未验证（DEFERRED）**：本轮不碰任何手机。三步验法：
  1. 被控端 `nycdesk_host.exe --allow-audio --listen <port> --profile test`，主控端连上，
     底栏「声音」点一次 → 标签应在 1 秒内变成 `声音 48/s`，手机扬声器能听到对方环境声；
  2. 被控端日志应出现 `audio_request ... allow=1`、`audio_state state=Streaming ... asc=2`、
     `audio_indicator state=Streaming user_visible=1`；主控端每秒 `framesPlayed` 增长；
  3. 拔掉麦克风（或禁用设备）→ 主控端标签回落并弹出「对方没有可用的麦克风」，
     被控端日志出现 `audio_state state=Error error=AUDIO_NO_DEVICE`。
- **Windows 上的真实采集/编码路径**只在 MSVC `/W4 /WX` 下编译过、没有用真麦克风跑过（本机
  没有可用的测试窗口与授权）。合成路径（`--audio-synthetic`）走真实会话、真实车道、真实
  包格式，但编码器是替身（不产生真 AAC 码流）。
- **系统声音（loopback）不在本轮范围**：WASAPI 的 `AUDCLNT_STREAMFLAGS_LOOPBACK` 与麦克风
  共用同一个 `IAudioClient` 形状，代价约 40 行（`GetService(IAudioCaptureClient)` 同一套
  采集线程即可，只需要把一个"渲染端点"的枚举换成 `eRender` + loopback 标志）。后续若要做，
  建议作为**第四个媒体源**（`stream_id=4`），不要混进麦克风这一路：两者的同意语义不同
  （系统声音不是"谁在说话"，而是"这台机器在放什么"）。
- **既有缺陷（观察，不在本任务范围）**：`camera_state` / 摄像头的 start 响应在线上会被发两次
  （宿主自己的 `publish_camera_state` 已发一次，`PeerSession` 在处理器返回后又发一次）。
  音频这一路已改成"处理器只填 response + 记账，发送由 PeerSession 统一做"。摄像头的同一个
  形状留待合并前统一处理（改它会动到摄像头那一路的日志/线上口径，需要单独一轮验证）。
