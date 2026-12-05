# NYCD-154 远程麦克风音频：独立于桌面视频与摄像头的第三路媒体源

分支 `feat/NYCD-154-audio`，起点 main `35d5109d`，本地提交（**未 push、未开 PR**，用户 2026-11-26
「暂不同步 GitHub」）。所有数字是本机当轮实测，命令写在对应小节；**没跑过的写 DEFERRED + 三步验法，不冒充通过**（§8）。

## 0. 结论

1. **协议扩到 schema_rev 24**：`session.audio_list(38)` / `audio_start(39)` / `audio_stop(40)` /
   `audio_state(41)` + 枚举 `AudioStreamState` + 结构体 `AudioDevice` + 错误码
   `AUDIO_NO_DEVICE(32)` / `AUDIO_BUSY(33)` / `AUDIO_DENIED(34)`。生成物 12 个文件（`gen.py --check` 绿，
   messages=55、errors=34、session=41），contract 门禁 29 项全绿。
2. **音频是第三条独立流**：`stream_id = 3`（`kAudioStreamId`，2 是客户端→被控端），
   与桌面视频（1）、摄像头（2）各走各的帧，AAC-LC raw 帧 + ASC 走 `media.header.duration_ms` 里的时长。
   发送队列新增 `SendClass::Audio`（Reliable > **Audio** > File > Video）：音频晚几毫秒没人听得出，
   键盘晚 100 ms 用户就点不准 —— 它只越过 File/Video，**不越过 Reliable**，且有自己的车道与账本。
3. **同意开关与摄像头独立**：`--allow-audio` **默认拒绝**（`HostConfig.allow_audio=false`），未授权时
   `audio_list` 回 `allowed=false` 且**一次后端都不碰**（设备表本身就是隐私）；拒绝路径有单测钉住。
4. **失败必须如实上报**：设备消失 → `AUDIO_NO_DEVICE` 并停流，**不**用持续交静音续命（本轮需求点名的错法）；
   系统隐私开关 → `AUDIO_DENIED`；被占用 → `AUDIO_BUSY`。
5. **Android 侧三态「声音」开关**：关 / 开（错误时给出可执行的一句：没有麦克风 / 已拒绝 / 被占用 / 链路），
   槽位从 6 变 7 并**在窄屏折两行**，不把触摸目标压到 48dp 以下。
6. **实测（本机当轮）**：MinGW ctest **81/81**；MSVC `/W4 /WX` **零告警** + ctest **32/32**；
   Android `:app:testDebugUnitTest --rerun-tasks` **817 用例 / 0 失败 / 2 跳过**；本批新增原生用例 19 条 +
   Android 用例 14 条。
7. **门禁 7/10**，两条卡在两个「预算型」上限上（不是断言、也不是判据），需要 Captain 拍板（§7）：
   `boundary`/`metrics` 的 `platform_max_loc=15000`（`native/win_media` 实测 **15083**，+83）与
   `dup` 的绝对 token 上限（实测 **18153 / cap 17943**，−210）。`--selftest` 43/44，唯一那一条
   （`partial_banner`）依赖「dup 为绿」，dup 绿即回 44/44。
8. **真机与真实麦克风路径未验**：本机只有编译级证据（MSVC 编过 WASAPI + MF AAC），合成麦克风路径跑通端到端；
   真机三步验法写在 §8。

## 1. 改了什么

### 1.1 协议（改源头，生成物一律重新生成）

| 位置 | 改动 |
|---|---|
| `protocol/schema/protocol.toml:216` | 头部注记 schema_rev 24 扩了什么 |
| `protocol/schema/protocol.toml:314` | 枚举 `AudioStreamState = [Starting, Streaming, Stopped, Denied, Error]`（与 `CameraStreamState` **同名不同枚举**：两条流的同意开关与状态机各自独立） |
| `protocol/schema/protocol.toml:398` | `struct AudioDevice{audio_id, name, is_default}` |
| `protocol/schema/protocol.toml:1432-1495` | `session.audio_list(38)` / `audio_start(39)` / `audio_stop(40)` / `audio_state(41)` |
| `protocol/schema/errors.toml:251-272` | `AUDIO_NO_DEVICE(32)` / `AUDIO_BUSY(33)` / `AUDIO_DENIED(34)` |
| `protocol/schema/protocol.toml` media.header | 第 17 字节 `reserved` → `duration_ms`（**偏移/字节数/类型不变**：20 字节头没有空位，而逐帧时长必须随帧走） |
| `protocol/codegen/model.py` | `SESSION_COUNT` 37→41、`ERROR_COUNT` 31→34 |
| `protocol/profiles.toml`、`tools/ci/rules.toml` | `schema_rev` 23→24（`[contract].schema_rev_max` 跟着走，`rules.lock.json` 重签，why 写在锁里） |

**线上判别键是 `sample_rate` 不是 `audio_id`**（`protocol.toml:1487-1490`）：`audio_id` 是可选的，
设备未定时生成器**省略**这个键，拿它做判别会把 denied/无设备那两条状态吞掉（红过的，见 §3-R4）。

### 1.2 native/common（共享层，纯逻辑、零 OS 依赖）

| 位置 | 行数 | 作用 |
|---|---|---|
| `include/nycdesk/media/audio.hpp` | 147 | 采集接口（48 kHz/16 bit/单声道）+ 码率夹取 + `AudioStartOutcome` |
| `include/nycdesk/media/audio_encoder.hpp` | 141 | `AudioEncoder` 接口 + `AacPcmFramer`（攒 1024 样本/帧，pts 按样本数推）+ `ParseAacLcAsc` |
| `src/media/audio_encoder.cpp` | 64 | 上面两段纯逻辑的实现（**本轮从 win_media 搬过来的**，见 §4） |
| `include/nycdesk/media/audio_pcm_ring.hpp` + `src/media/audio_pcm_ring.cpp` | 53+63 | 采集线程 push / 主循环 take 的 PCM 环形缓冲，超容量丢**最旧**并计数（同样是从 win_media 搬来的） |
| `include/nycdesk/media/audio_timing.hpp` | 56 | 逐帧时长 21/22 ms 交替、累计不漂（差分取整） |
| `src/media/audio_synthetic.cpp` | 164 | 合成麦克风（`--audio-synthetic`，没有声卡的机器/CI 跑端到端） |
| `include/nycdesk/session/audio_session.hpp` + `src/session/audio_session.cpp` | 105+229 | 会话状态机：同意判定、起停、换设备先停旧的、设备消失 → 状态，与 `camera_session` 同构但独立 |
| `include/nycdesk/session/audio_wire.hpp` | 42 | 音频帧的线上封装（`SendMediaPacket(... kind, cls, duration_ms)`） |
| `include/nycdesk/transport/message_sink.hpp:31` | — | `SendClass::Audio = 1`（Reliable > Audio > File > Video），车道容量 256 KB |
| `include/nycdesk/session/peer_session.hpp:50` | — | `kAudioStreamId = 3`；重组器 `max_known_stream_id=3` |
| `include/nycdesk/protocol_dispatch.hpp` | — | 手写判别谓词（音频四条消息） |
| `src/session/host_runner.cpp` | +300 | 音频接线：`audio_list/start/stop` 处理、每拍 `pump_audio()`（采集 → 编码 → 发包）、`publish_audio_state` + `report_audio_state`（**只报一次**）、`audio_tx` 统计行、`AudioShutdownGuard` |

### 1.3 平台层（只调 OS API）

| 位置 | 行数 | 作用 |
|---|---|---|
| `native/win_media/audio_wasapi.cpp` | 460 | WASAPI **共享模式** + `AUTOCONVERTPCM`（48k/16bit/单声道交给音频引擎转），独立采集线程，`AUDCLNT_E_DEVICE_INVALIDATED` → `lost_` |
| `native/win_media/audio_encoder_mf.cpp` | 407 | MF AAC Encoder MFT（AAC-LC、`MF_MT_AAC_PAYLOAD_TYPE=0` raw），ASC 取自 `MF_MT_USER_DATA` 尾部两字节；**改用 `mf_common.hpp` 的样本/输出泵**，不再手抄一份 |
| `native/linux_media/audio_backend_linux.cpp` | 43 | 明确 `NotSupported`（Linux 没有本轮授权的实现），不假装有 |
| `native/win_media/win_internal.hpp` | — | `Utf8FromWide` / `HandleDigest` 只留一份（改前 audio/camera/display/encoder_probe 各贴一遍） |
| `native/host/main.cpp:153,408,808` | — | `--allow-audio`（默认拒绝）/ `--audio-synthetic`；启动打 `audio_backend platform=windows supported=… devices=…` |

**平台层边界**：两个音频文件里没有任何协议枚举、错误码字符串、JSON 或坐标数学；三种失败结果通过
`AudioStartOutcome` 交给会话层翻译成错误码。

### 1.4 Android（主控端）

| 位置 | 作用 |
|---|---|
| `protocol/AudioMsg.kt` | audio_list/start/stop/state 的编解码（只读 x_norm 那套约定不涉及）+ ASC 与设备表 |
| `media/AudioJitterBuffer.kt` | 目标水位 80 ms（60–120 区间）、补静音不提前播、超 120 ms 丢最旧 |
| `media/AudioPlayer.kt` | `MediaCodec(audio/mp4a-latm)` + `AudioTrack` 播放线程；ASC 来自 `audio_state` |
| `media/MediaHeader.kt` | `durationMs`、`KIND_AUDIO`、`STREAM_AUDIO = 3` |
| `net/SessionClient.kt` | 音频包回调 + `sendAudioStart/Stop` |
| `view/SessionDock.kt` | AUDIO 槽（`SLOT_MAX` 6→7）+ `SessionDockLayout.perLine/lines`：一排放不下就**折行**，底栏按行数变厚 |
| `MainActivity.kt:5882-6014` | `toggleAudio` / `onAudioList` / `onAudioState` / `applyAudioUi`（三态文案）/ `refreshAudioReadout` / `stopAudioPlayback`；`rebuildDockSlots` 改行列网格（几何仍由 `SessionDockLayout` 一处算） |
| `res/drawable/ic_dock_audio.xml` | 图标（仓库无图标库，自绘 vector） |

### 1.5 测试（新断言必须能红，红过的记录在 §3）

| 位置 | 条数 | 钉什么 |
|---|---|---|
| `tests/native/audio_session_test.cpp` | 6 | 默认拒绝且不碰后端、设备消失必须报 NO_DEVICE、换设备先停旧的、`audio_*` 与 `camera_*` 线上互斥 |
| `tests/native/audio_codec_test.cpp` | 6 | 环形缓冲丢最旧并计数、零容量丢弃不计过载、攒帧 pts 按样本数推、复位丢半帧、ASC 取尾两字节且拒绝非 LC |
| `tests/native/audio_timing_test.cpp` | 3 | 帧时长 21/22 交替、累计 48 帧仍 1024 ms 级不漂 |
| `tests/native/host_audio_test.cpp` | 4 | 宿主端到端（合成麦克风）：48 包/秒、视频不受影响、denied=1 且 0 包 |
| `tests/native/send_queue_test.cpp` | +2 | `Audio` 类越过 File/Video、不越过 Reliable；音频车道独立不死锁 |
| `apps/android/.../media/AudioJitterBufferTest.kt`、`protocol/AudioMsgTest.kt` | 7+7 | 水位/补静音/丢最旧/迟到丢帧；消息编解码与三态文案 |
| `apps/android/.../view/SessionDockTest.kt`、`SessionDockLayoutTest.kt` | 9+7 | 7 槽、窄屏折行且每枚 ≥48dp、槽位不重叠、抽屉不压底栏 |

## 2. 怎么验的（命令 + 数字）

```
# 原生（MinGW）—— 分支自报的树
cd native && cmake --preset common-mingw-debug && cmake --build --preset common-mingw-debug
ctest --test-dir ../build/ci/common-mingw-debug -E local_input
   → 100% tests passed, 0 tests failed out of 81（local_input 按设计 skip）

# 原生（MSVC /W4 /WX）—— 发布构建口径
CMAKE_BUILD_PARALLEL_LEVEL=2 bash tools/build/build_win_media.sh
   → PASS：win_media 构建成功，零告警（rc=0，日志里 "warning" 计数 0）
ctest --test-dir build/win_media
   → 100% tests passed, 0 tests failed out of 32

# 协议
python protocol/codegen/gen.py --check
   → codegen check: 12 file(s) up to date (schema_rev=24, messages=55, errors=34)

# Android
cd apps/android && ./gradlew :app:testDebugUnitTest --offline --rerun-tasks
   → BUILD SUCCESSFUL；test-results 合计 817 用例 / 0 失败 / 2 跳过

# 门禁（10 道）
python tools/ci/runall.py
   → PASS common_sync / contract / scancode / secret / trustpin / authgate / rules_guard
     FAIL dup（18153/1196212，cap 17943，headroom −210）
     FAIL boundary（native/win_media 15083 > 15000）
     FAIL metrics（platform_loc 超线；reuse 0.6957 ≥ 0.6、dup_ratio 1.52% ≤ 3% 都过）
python tools/ci/runall.py --selftest → 43/44（唯一 MISS 是 partial_banner，它要求 dup 为绿）
```

## 3. 红过的记录（每条新断言附「我怎么让它红」）

| # | 断言/能力 | 我做的破坏 | 观察到的红 |
|---|---|---|---|
| R1 | 音频独立于视频，`pump_audio` 每拍都要发 | 把 `pump_audio` 改成 no-op | `host_audio`：`audio_packets=0 … 0 包/秒`，rate/healthy/frames_in 全红 |
| R2 | 关音频不许影响视频 | `audio_stop` 处理里顺手置 `video_done=true` | 「关音频前视频 10 包/秒，之后 0 包/秒」——红 |
| R3 | 未授权时不许碰后端 | `AudioSession::Start` 忽略 `allowed` | `enumerate_calls=1/start_calls=1`（应为 0），state 不是 Denied，8 处断言红 |
| R4 | 状态判别必须用 `sample_rate` | 判别键改成 `audio_id`（生成器省略空串 → 落空） | `denied_states=0`：`AUDIO_DENIED` 那条状态在线上根本没被识别 |
| R5 | 设备消失必须上报 | `TakeDeviceLost()` 吞掉、返回 false | 状态停在 `Streaming`（5 处断言红），而不是 `AUDIO_NO_DEVICE` |
| R6 | 底栏 7 槽不许小于 48dp | 上一版按「一排等分」排 7 枚 | `SessionDockLayoutTest`：320dp 竖屏每枚 86×112 px < 96 px —— 这条红是真问题，改法是折行（§1.4） |
| R7 | 抖动缓冲补静音而不是提前播 | 实现正确、用例算错缺口（我把 6/7/8 三帧写成 1..9 的 8 帧缺口；又漏了 3 号帧仍在队列里） | `AudioJitterBufferTest` 2 条红 → 修正**用例**（实现没动），并加了「静音排在 3 号之后、6 号之前，一帧不许提前」的顺序断言 |

## 4. 平台层搬移（boundary 的第一轮根因处理）

`boundary` 初测红在 `native/win_media` 15197（>15000）。诊断：本批新增的是 WASAPI 采集与 MF AAC 编码
（808 代码行），其中**约 150 行不是 OS API**。按 README 的四层归属，这些逻辑不该待在平台层：

1. PCM 环形缓冲（线程安全的 push/take、超容量丢最旧、丢弃计数）→ `common/media/audio_pcm_ring.{hpp,cpp}`；
2. AAC 攒帧（1024 样本/帧 + 按样本数推 pts）与 ASC 解析（`MF_MT_USER_DATA` 尾部两字节 + LC 判定）
   → `common/media/audio_encoder.{hpp,cpp}`；
3. 4 份逐字相同的 `ToUtf8`（audio/camera/display/encoder_probe）与 2 份设备 id 摘要 → `win_internal.hpp`
   的 `Utf8FromWide` / `HandleDigest`（顺手消掉一份重复；边界规则②「可复用逻辑必须在 native/common」
   对「宽字符转 UTF-8」这种确实与 OS 句柄打交道的代码按「平台内共享头」处理）；
4. `audio_encoder_mf.cpp` 里手抄的 MFT 样本/输出泵改用 `mf_common.hpp` 现成的
   `MakeSampleFromBytes / SubmitFrame / FetchOutput / TakeFrameSample`（同一条 MFT 协议不许有第二套实现）；
5. `audio_wasapi.cpp` 里两处几乎相同的端点枚举循环合成 `CollectEndpoints`。

净效果：**15197 → 15083**（win_media 里减去约 114 行非 OS 代码，同时 common 增加可单测的两段纯逻辑），
仍超上限 83 行。**剩下的是纯 Win32/COM 调用，不能出平台层**（出了就是第二层归属错误）。见 §7 待拍板。

## 5. 线上格式与语义（给后来的线程）

- `media.header` 20 字节：`dimensions=[-1,1,-1,-1,-1,-1,-1]`，`stream_id=3` 标识音频；
  第 17 字节是 `duration_ms`（视频写 0 = 未知，解码端按帧率推）。
- `audio_state` 一次会话里发**一次**（`publish_audio_state` 与 PeerSession 的响应曾经各发一次，
  `report_audio_state` 拆开之后线上只有一条；`denied_states=0` 那次红就是拆分前的重复发送引起的）。
- **已知未改**：`camera_state` 今天在线上确实发两次（host `publish_camera_state` + PeerSession 响应），
  与音频是同一个模式；本轮按「不动摄像头」的边界没修，记录在 `docs/remote-audio.md` §9。
- ASC（AudioSpecificConfig）随 `audio_state` 下发，Android 建 `MediaCodec` 的 `csd-0` 就是它；
  拿不到 ASC 时编码器返回 `NotSupported`，**不许猜**。

## 6. 文档

- `docs/remote-audio.md`（146 行）：协议四条消息与三种失败、抖动缓冲参数为什么是 60–120 ms、
  为什么 raw AAC + ASC 而不是 ADTS、`--allow-audio` 默认拒绝的同意模型、§9 已知遗留。
- `protocol/README.md`：四条消息与三条错误码进表。

## 7. 需要 Captain 拍板（两条「预算型」上限）

| 门禁 | 现状 | 我的判断 |
|---|---|---|
| `boundary` + `metrics` 的 `platform_max_loc = 15000` | `native/win_media` **15083**（本批 +694 净 OS 代码，已把 114 行非 OS 逻辑搬回 common） | 规则原文是「超限需架构评审」。我的评审结论：这是新的平台职责（WASAPI + MF AAC），剩下 83 行无一处能合法出平台层。建议 15000 → **15500**（why 写进锁文件），下一次平台功能还有余量 |
| `dup` 绝对 token 上限（1.5% × 总 token，cap 17943） | **18153**（headroom −210；本批已从 18559 降到 18153，净减 406） | 我这批**没有任何一个重复窗口**涉及音频文件（实测 top-10 全是既有的跨模块对：socket linux/win 98+84+84、两份测试头 91/67、ecdsa 82、tls 69、client main 68/67、host_instance 67）。要绿只能去抽**别人线程的文件**里的公共段（改 `socket_linux/win`、两个测试文件），那超出本任务书的路径；抬 ratio 是 CREW 明令禁止的「凑绿」。请裁决：(a) 授权我抽那几处既有重复；(b) 本批以 dup 红 + 上述数字交付；(c) 别的处置 |

`rules.lock.json` 已按规程重签过一次（`contract.schema_rev_max 23→24`，why 写在锁里，50 个 key 全绿）。

## 8. 没做到的 / DEFERRED（不许当通过）

1. **真机（Android）**：DEFERRED。本机没有授权测试机（用户 2026-12-04：`192.168.110.7` 不是测试机，
   默认不碰任何手机）。三步验法：① 被控端 `nycdesk_host.exe --allow-audio`；
   ② 主控端连上后点「声音」→ 应显示「声音 开」且能听到被控端麦克风（对着麦克风说话）；
   ③ 拔掉被控端麦克风（或禁用设备）→ 主控端 3 秒内应显示「没有麦克风」而不是"仍然开着但没声音"。
2. **真实麦克风 → 真实 AAC 解码**：DEFERRED。Windows 上 `audio_wasapi.cpp` + `audio_encoder_mf.cpp`
   只有编译级证据（MSVC `/W4 /WX` 零告警）；端到端跑通的是 `--audio-synthetic`（假编码器）。
   **从未有一份真实 AAC 码流被 Android 的 MediaCodec 解出来过。** 三步验法：① 被控端
   `--allow-audio`（不带 `--audio-synthetic`），看日志出现 `audio_backend platform=windows supported=1 devices=N`
   与 `audio_tx` 行；② 主控端 `adb logcat | grep AudioPlayer` 应出现 `codec=audio/mp4a-latm` 与
   `underrun=0`；③ 录 10 秒人声，主观确认无持续爆音（抖动缓冲目标水位 80 ms）。
3. **Linux 被控端音频**：`NotSupported`（本轮未授权实现），主控端看到的是「被控端不支持麦克风」。
4. **`--allow-audio` 与系统隐私开关的交叉**：单测只覆盖会话层的拒绝判定；系统隐私开关那条
   （`E_ACCESSDENIED` → `AudioDenied`）只有代码路径，从未在真机上撞到过。
5. **回环自测（建议下一个线程做）**：被控端把采集到的 PCM 直接喂回本机播放，能在没有第二台设备时
   验证「采集 → 编码 → 解码」整链（不经过网络）。本轮没做，避免超出任务边界。

## 9. 提交

单次本地提交，信息里写明：`schema_rev 23→24`、四条 `audio_*` 消息、`platform_max_loc`/`dup` 两处
上限的处置结论（随 §7 的裁决落实）。分支：`feat/NYCD-154-audio`。
