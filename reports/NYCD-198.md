# NYCD-198 Android 主控端 × Windows 被控端：摄像头与声音

分支 `nycd198`（从 main `f8e08033`）。提交序列：
`503f2d1e`（摄像头/声音第一版）、`59200922`（配对码统一，用户当日追加，**被评审退回**）、
`7f083b5a`（报告）、`46980d75`（配对码按评审重做）、`cc44f959`（摄像头逐流预算与保底配额）、
`63a323ee`（声音电平/增益/分段延迟 + 媒体音量）、本文件所在提交（报告）。head 以分支为准，未 push。


## 0. 第二批（2026-12-09 晚）：评审退回项重做 + 摄像头逐流预算 + 声音可观测

### 0.1 配对码「四处统一」按评审重做（`46980d75`）

评审退回的理由是**四端各写一套规则、向量表只有 native 一处在读** —— 那正是 NYCD-18
「夹具与实现错在同一个假设上，单测永远绿」的形状。重做后的规则只有一条：

* normalize **只做两件事**：去掉 U+0020 与 U+002D，把 ASCII a-z 折成大写；
* 长度按**码点**算，6–64（不是字节、不是 UTF-16 单元）；
* 其它空白、控制字符、`@` 一律拒，且错误信息**点名那个字符**。

`tests/fixtures/paircode_vectors.json` 是唯一的一份向量表（24 条，字段
`input/normalized/ok/error_contains/why`），四个测试都读它：
`tests/native/pair_code_test.cpp`、`registry/paircode_test.go`、`ConnectCodeTest.kt`、
`connect_string_test.dart`（Kotlin/Dart 从工作目录向上找这份文件）。
契约门禁加 check #30 `pair_code_vectors`：四端测试里少一处对向量文件的引用就红
（已实测：拿掉其中一端的引用后该 check 报红）。

进程级 e2e（端口 17930，`--require-code 'aB3!x9'`）：`aB3!x9` / `aB3! x9` / `aB3!-x9` /
`ab3!X9` 四种写法都 `srp_ok`；`aB3!x8` → `srp_failed code=AUTH_FAILED`；
`--code 'aB3@x9'` 与 `--require-code 'ab3x9'` 被拒且信息点名原因。

### 0.2 摄像头：单独一条发送道 + 保底配额 + 逐流计数（`cc44f959`）

**根因**（三处，同一件事的三张脸）：摄像头帧与桌面帧共用 `SendClass::Video` 这一条道、
同一个 250 ms 预算；`pump_camera` 的积压判据读的是 `stats().video.queued_bytes`（**桌面**那条道），
桌面一积压就把摄像头帧整帧丢掉；外加「桌面这一拍有帧 → 摄像头这一拍不动」。
桌面码率是摄像头的十倍，于是摄像头被稳定挤到 0 帧，而且日志里**一行都没有**（`camera_live`
当时只在发帧成功时才打）。

改法（仍是同一条通道、同一个 `SendQueue`，**没有**改成三条独立连接）：
`SendClass::Camera` 独立道 + 独立配额 256 KB + `stats.camera` 独立记账；Pump 里排在
File/Video 之前、一轮最多 8 条、通道背压时**保底一条**（整拍只给一次）；`pump_camera`
去掉「桌面优先」的取帧闸门，判据换成摄像头自己这条道的 400 ms 预算（128 KB 地板）；
`camera_live` 每秒一行，与有没有发出帧无关。

模拟器实测（Windows 宿主 `--camera-synthetic`，Android 模拟机）：

```
camera_live fps=15.0 kbps=25.1 target_fps=15 target_kbps=800 queued_bytes=0 dropped_stale=0 send_failures=0 state=Streaming
```

连续 4 分钟稳定 15.0 fps、`dropped_stale=0`、`queued_bytes=0`。主控端
`camera_no_frame … assembled_frames=1764`（每秒 +15）：包到了、也装配成整帧了。

**仍差一跳（本轮未修，如实记）**：小窗仍显示「等待画面」，且全程没有 `camera_first_frame`、
没有 `camera_decoder_failed` —— 说明卡在主控端**给小窗接解码器/Surface** 这一跳
（`launchCameraDecoder` 的 Surface 回调），不是发送侧。下一步就是那一个回调。

### 0.3 声音：电平 / 增益 / 分段延迟 / 系统媒体音量（`63a323ee`）

用户两句话拆成四个数：「特别小」→ 采集 RMS dBFS；「调大了有杂音」→ 实际增益 vs 请求增益
+ 限幅/削顶计数；「延迟大」→ 五段延迟。

* 宿主新增 `media/audio_level.hpp`（纯算术）：静音报 **-120 dBFS 而不是 0**（0 = 满刻度），
  RMS 与峰值分开（拿峰值当 RMS 会把所有读数报高 3 dB 以上），`ApplyGain` 按块峰值
  **自动限幅**到不削顶并回报实际 dB 与限幅次数；`--audio-gain-db`（-24..24，默认 0）。
* 每秒一行 `audio_live`，与有没有发出帧无关。`enc_ms` 用「最近一次 Encode 提交」算，
  不用按块排队的队列（采集块 10 ms 与 AAC 帧 21 ms 粒度不同，队列会以 2:1 越攒越长 ——
  实测那种写法 enc_ms 每秒涨 550 ms 而帧率完全正常，是个很能骗人的假象）。
* 主控端新增 `media/AudioLatency.kt`（纯函数）：queue / decode / jitter / playout / net
  五段与合计；缺段 != 0，缺段样本标 `complete=false`，网络段只能是 rtt/2（0 = 未测量）。

模拟器实测（合成音 440 Hz、幅度 0.25 → 理论 -15.05 / -12.04 dBFS）：

```
宿主  audio_live fps=47.0 kbps=64.1 rms_dbfs=-15.1 peak_dbfs=-12.0 gain_db=18.0 gain_applied_db=12.0 gain_limited=100 clipped=0 enc_ms=0.2 queue_ms=0.0 state=Streaming
主控  audio_diag packets=2330 played=2327 jitter_ms=63 music_vol=7/15 latency=[queue=39ms decode=130ms jitter=8ms playout=115ms net=未知 e2e≈292ms（不完整）] rtt_ms=0
音量键 keyevent 24 ×2 → music_vol 5/15 → 6/15 → 7/15；调到 0 → audio_volume music_stream=0 hint=按音量键调大
```

四个结论：电平口径与合成源的理论值对得上；+18 dB 请求被限幅到 +12 dB 且 `clipped=0`
（不静默削顶）；音量键确实作用在这条媒体流上；分段延迟当场指出**最大一块是播放缓冲**
（playout ≈ 240 ms，因为 AudioTrack 给的是 250 ms 缓冲），不是网络。

### 0.4 本轮数字（分支自报，全部本轮实测）

- 原生：`ctest --test-dir build/ci/common-mingw-debug` → **87/87**；MSVC `win_media` `/W4 /WX` **零告警**。
- Android：`./gradlew :app:testDebugUnitTest --rerun-tasks` → **1348 / 0 失败 / 3 跳过**（上一轮 1344）。
- Flutter：`analyze` 零问题；`test -j 1` → **804 通过 / 2 跳过**。
- 门禁 `tools/ci/runall.py`：**10/10**（`contract checks=30`）；`--selftest` **44/44**；
  `gen.py --check` 12 个文件最新（schema_rev=25）。
- dup：**22128 / cap 22519，余量 391**（`input_digest=df6c96ec53e2`，按实测重签，**cap 公式与阈值未改**）。
- `boundary`：`native/win_media` **15047/15100 未动**；`apps/android/app/src/main` 14838。
- Release APK（未签名）：`app-release-unsigned.apk`，versionName **0.5.0**、versionCode **500**、
  1347044 字节、sha256 前 16 位 **e1532e9342e88348**。本工作树没有 `keystore.properties`，
  签名仍由交付脚本负责（与上一轮同一状态）。

### 0.5 本轮的三问

- 摄像头独立道 + 保底配额 + `camera_live`：必须=是；客户需要=是；缺了达不到要求=是。
- 音频电平/增益/`audio_live`：必须=是；客户需要=是；缺了达不到要求=是。
- `AudioLatency` 五段 + `music_vol` + 音量 0 提示：必须=是；客户需要=是；缺了达不到要求=是。
- `lastPolledSeq`（抖动缓冲交出的帧带序号）：必须=是（否则延迟算到不存在的包上）；客户需要=否；缺了达不到要求=是。
- `--audio-gain-db`：必须=否（**默认 0 时功能不变**）；客户需要=是（麦克风小的机器）；缺了达不到要求=否
  —— 它是个选项，不改变默认路径。

### 0.6 没做到的部分（DEFERRED，与原因）

- **摄像头小窗接解码器那一跳**：模拟器上 `assembled_frames` 在涨、画面不动。原因未定，
  证据指向 Surface 回调没到（无 `camera_first_frame` / 无解码器错误行）。留给下一跳。
- **真机**：用户明示今天只用模拟器，`.7` 与其它真机一律没碰。真机验法：
  1) 装本轮 APK（versionCode 500）到手机；2) 连一台带麦克风的电脑，开「声音」，
     听是否有声并按音量键看音量条是否变化（对应 `music_vol` 那行）；
  3) 开「摄像头」，看小窗是否出画；若仍是「等待画面」，把 `logcat | grep -E "camera_no_frame|assembled_frames"`
     那一行的 `assembled_frames` 数报回来（>0 即证明是呈现那一跳，不是链路）。
- **`net=未知`**：直连路径在会话层没有 RTT 测量点，`rtt_ms=0`，所以 e2e 标「不完整」。
  打洞/中继路径会带上实测值。没有编一个数来凑完整。


## 0.7 第三批（2026-12-09 深夜）：摄像头最后一跳闭环

第二批把「帧发不出去」修好了，但主控端小窗仍然只有「等待画面」。这一批查到底，两个根因，
**都在我自己的改动里**。

### 根因一：宿主漏发关键帧位（决定性）

`drain_camera_encoded` 为了走 `SendClass::Camera` 把编码包重装进一个 `EncodedPacket wire{}`，
只拷了 `data/size/pts_us`，**漏了 `keyframe`**。线上于是每一片摄像头帧都是 delta，而主控端的
`KeyframeGate` 只从 IDR 起解 —— 帧到得整整齐齐（`assembled_frames` 一路涨到 1764）、解码器
一个输出都不给、日志里**一行错误都没有**。

证据（同一台模拟机，前后各一次）：

```
修前  camera_no_frame … assembled_frames=1764（没有任何 camera_first_frame，也没有解码器日志）
修后  NycdeskVideo: first input queued: bytes=1357 keyframe=true frameId=30
      NycdeskVideo: first output rendered (flags=0)
      NycdeskMain:  camera_first_frame frames=37 size=640x480
```

修法一行：`wire.keyframe = packet.keyframe;`。

### 根因二：关掉再打开时 Surface 不再回调

关摄像头时 `DecoderSlot.release()` 拆了解码器，但面板只是 `GONE`，SurfaceView 的 Surface
**没有销毁**，于是再打开时 `surfaceCreated` 不会再回调 —— 建解码器的唯一入口就此错过，
日志是 `camera_no_frame … decoder=false`。现在面板变可见时若 Surface 已有效就直接建
（判据在 `CameraSurfaceGate`，JVM 单测四条）。证据：第二次打开时
`codec started (surface=…mNativeObject=126425618569984)` → `camera_first_frame frames=186`，
同一个 Surface 对象、解码器重建成功。

### 三条硬指标（模拟机，宿主 `--camera-synthetic`）

| 指标 | 实测 |
|---|---|
| `camera_first_frame` 出现 | 每次打开都有；关掉再打开再来一次（`frames=33` / `frames=186`） |
| 小窗区域像素随时间变化 | **24.1 %**（`screenrecord` 抽两帧，间隔 1.5 s，视频区 31570 px 差 7620 px） |
| 关掉后区域回到背景 | 均值 **4.7**、标准差 **0.000**（纯色）；开着时同一区域均值 45.9，开关两态差 55.7 % |

**这里有一条测量教训**：一开始我用 `screencap` 连拍两张比像素，得到 0.0 % 变化，差点判成
「画面冻住」。而同一时刻 `dumpsys SurfaceFlinger --latency <摄像头层>` 显示这一层每 ~67 ms
一帧（15 fps）、`render diag rendered=… inputs=…` 也在每秒 +15。换 `screenrecord` 抽帧才看到
24.1 % —— **这个模拟机（swiftshader）的 `screencap` 对 SurfaceView 层返回的是旧快照**。
以后验"画面在动"一律用 `screenrecord` 抽帧，不拿单张截图当证据。

### 失败路径有话 + 两条文案

* 摄像头：统一抬头「**摄像头画面解码没能启动：**」+ 四种原因（没 Surface / 被控端没发 /
  收到了但解不出来（带帧数）/ 解码器原话），判据在 `CameraProblemText`（JVM 单测四条）。
  实测那一轮日志原文：`reason=摄像头画面解码没能启动：画面输出还没就绪（小窗的 Surface 或解码器没建起来）`。
* 连接失败行改成 `失败于：<阶段>（直连 / 中继 / 服务器模式）`（`ConnectProgress.failureStatus`）：
  `connectStage` 是整页共用的字段，上一次服务器模式的「连接信令服务器」会留下来，
  直连失败就报成信令。
* 信令页的输入框只收配对码：贴「码@主机:端口」会被挡下并指到「直连」页；
  文案写明两种串的语义。intent `--es connect` 那条自动化入口照同一条规矩拆开
  （服务器写进列表、字段只留码），联调不会失效。

### 本轮数字

- Android：`./gradlew :app:testDebugUnitTest --rerun-tasks` → **1366 / 0 失败 / 3 跳过**（上一轮 1348；本轮新增 9 条判据用例）。
- 原生：`ctest` → **87/87**；MSVC `win_media` 零告警。
- 门禁 **10/10**（`contract checks=30`）；`--selftest` **44/44**；`gen.py --check` 12 文件最新。
- dup：**22128 / cap 22567，余量 439**（`input_digest=a1455e45b528`，按实测重签，阈值未改）。
- 签名 release APK：`app-release.apk`，versionName **0.5.1**、versionCode **501**、1355044 字节、
  sha256 前 16 位 **f59a01f64d228331**，`apksigner verify` 证书 SHA-256 `eaec04c8…9ca6`（CN=NYCDesk）。
- 三问（本轮新增）：关键帧位修复=必须（没它画面永不出）；Surface 复用判据=必须；
  `render diag` 一行=必须（"帧在到"与"帧在上屏"必须能分开）；两条文案=必须（用户实测撞到）。

### 仍然 DEFERRED

真机（`.7` 今天不碰）：装 0.5.1 包 → 连一台电脑 → 开摄像头，看小窗是否出画；
若不出，`logcat | grep -E "camera_first_frame|camera_no_frame"` 那一行会直接给原因。

## 1. 一句话结论

- **摄像头**断在**主控端呈现这一跳**：Windows 被控端一直是对的（合成摄像头 766 帧、编码器 `mf_software 640x480`、CLI 收 20 帧零解码错误），
  而 Android 侧从来没有消费 `onCameraFrame` —— 没有第二个解码器、没有 Surface、**界面上根本没有摄像头视图**，属于「只做了开关、没做呈现」。
  现在点了会出画中画（640×480 活画面，可关），4 秒没画面会说原因。
- **声音**断在**「开着但没有任何解释」这一跳**：宿主发得出（`audio_tx frames=2603`），Android 也能解码并播（`packets=387 played=444`），
  但**每秒的媒体节拍在会话首帧一到就被 `removeCallbacks` 掉了** —— 声音读数、解码器错误、首帧兜底全部在首帧之后失效，
  于是任何失败都表现为「点了没声音，也没有一句话」。另外两条路的默认授权是**关的**，而被拒文案指向一个**不存在的开关位置**。
  现在：节拍活到会话结束，每 5 秒一行 `audio_diag`，三种成因各一句人话，被拒文案改成真实路径 + 「要重新允许被控」。

## 2. 链路逐跳

### A. 摄像头（协议 32–35，stream_id=1）

| 跳 | 证据 | 修前 | 修后 |
|---|---|---|---|
| 1 Android 发请求 | logcat `dock_tap=camera phase=STARTING`；宿主 `camera_request camera_id= width=640 …` | 通 | 通 |
| 2 Windows 开摄像头 | `camera_backend ok=1 synthetic=1`、`camera_encoder ok=1 size=640x480`、`camera_tx frames=766` | 通 | 通 |
| 3 帧到主控端 | CLI `camera_rx frames=20 decode_errors=0` + 落图 640×480；Android `camera_first_frame frames=32 size=640x480` | 通（但只被计数） | 通 |
| 4 解码与显示 | 修前：`sess.onCameraFrame` 从未赋值，无第二个解码器/无 Surface；修后：`camera_first_frame`，小窗区域两帧间 44569/124440 像素变化（桌面静止区 2400） | **断** | 通 |
| 5 失败时说什么 | 修前：`Streaming` 即显示「已开」，4 秒无帧也无一字；修后 `watchCameraFirstFrame` 4 秒后把「被控端已开摄像头，但 N 秒没有画面」挂到开关 hint | **静默** | 有话说 |

### B. 声音（协议 38–41，stream_id=3）

| 跳 | 证据 | 修前 | 修后 |
|---|---|---|---|
| 1 Android 发请求 | `dock_tap=audio phase=STARTING`；宿主 `audio_request audio_id= kbps=64 allow=1` | 通 | 通 |
| 2 Windows 采集+编码 | `audio_encoder ok=1 sample_rate=48000 channels=1 kbps=64 frame_ms=21`、`audio_tx frames=2603 bytes=444369` | 通 | 通 |
| 3 PCM/AAC 到主控端 | 修前**无法观测**（节拍已死）；修后 `audio_diag packets=387` | 不可见 | 通 |
| 4 解码 + AudioTrack | 修前：解码器/AudioTrack 确实建成了（`C2SoftAacDec 48000/1`、`AudioFlinger frameCount 12000`），但**失败也看不出来**；修后 `played=444 jitter_ms=0 playing=true` | 通但不可观测 | 通 |
| 5 静默失败的解释 | 修前：无；修后 `AudioPlaybackWatch` 三句（一个包没收到 / 收到没播出去+原因 / 播过又停了几秒） | **静默** | 有话说 |

## 3. 修了什么（症状 → 根因 → 改法 → 证据）

1. **「点摄像头没有视频界面和画面」→ 没有呈现层 → 加画中画**
   - `view/CameraPreviewLayout.kt`（新，纯几何）+ `MainActivity.buildCameraPanel/applyCameraPanel/placeCameraPanel/launchCameraDecoder/watchCameraFirstFrame`。
   - 第二个 `VideoDecoder` 绑自己的 Surface；按解码出来的真实宽高比摆（640×480 不会被拉成 16:9），右上角、留边距、不超半屏高。
   - × 与底栏那一枚是**同一件事**（关掉被控端摄像头），不留「画面没了但摄像头还亮着」这种状态。
   - `VideoDecoder` 新增 `hintWidth/hintHeight`：模拟机的软解会把 configure 的提示值当真实尺寸报一次，桌面提示 1920×1080 无所谓，
     摄像头提示 1920×1080 会把 4:3 摆成 16:9。摄像头传 640×480。
   - 证据：`camera_first_frame frames=32 size=640x480`；小窗区域两帧间 44569/124440 像素变化；关掉后该区域回到桌面底色（mean 5.9/16.5/29.6），宿主 `camera_stop`。
2. **「听不到声音」的静默 → 每秒节拍在首帧后被取消 → 节拍活到会话结束 + 中间量**
   - `onFirstFrame` 里删掉 `videoDiagHandler.removeCallbacks(videoDiagTick)`（那句话原本只为占位文案写）。
   - `AudioPlaybackWatch`（新，纯 Kotlin）：没收到包 / 收到没播（带原因）/ 播过又停，三句分开说。
   - `refreshAudioRate` 每 5 拍打一行 `audio_diag packets/played/silence/gaps/late/overflow/jitter/error`。
   - 证据：修前一场会话只有 `audio_playback_start` 之后再无任何音频日志；修后 `audio_diag packets=191 played=207 … playing=true`。
3. **「照着提示也开不了」→ 被拒文案指向不存在的开关 → 改成真实路径 + 重启要求**
   - `MediaSwitch.deniedHint()`：`设置 → 通用 → 媒体支持` + 「然后重新点一次『允许被控』（正在运行的被控端仍按启动时的授权执行）」。
   - 改前写的是「被控端 → 直连 → 允许主控端查看本机摄像头」，那个位置只有一张**只读**的媒体授权卡。
4. **`--help` 里查不到摄像头开关** → `native/host/main.cpp` 补 `--allow-camera` / `--camera-synthetic` 两行。
5. **一次 `camera_start` 收到两条 `camera_state`** → `host_runner.cpp` 拆 `report_camera_state`（只记账）与 `publish_camera_state`（记账+发送），
   处理器里改用 report（响应由 PeerSession 统一发）。证据：CLI 由打印两条变一条，宿主每会话恰好一条。
6. **配对码三套要求（用户当日追加）→ 统一成一条**
   - 四处（C++ `pair_code.hpp` / Go `registry` / Dart 设置页 / Android `ConnectCode`）统一为「规范化后 ≥ 6 位、字符不限、无上限」；
     空格与连字符仍不计入（手抄容错），拉丁小写仍转大写；生成侧不变（31 字母表、8 位、4-4 分组）。
   - Android 连接串按**最后一个** `@` 分隔（码里可带 `@`），两段都有 `@` 时报错要求分开填。
   - 共享向量 `tests/fixtures/paircode_vectors.json` 重写（31 条），三端单测读同一份。
   - 证据：Go `go vet ./...` + `go test ./...` 绿；Flutter `analyze` 零问题、`test -j 1` 793 通过/2 跳过；原生 `pair_code`/`host_settings` 转绿；Android 单测 1344/0/3。

### 每条新断言的「怎么让它红」

- `CameraPreviewLayoutTest`：把 `left` 改成 `stageW - width` → 「右边缘留边距」红；`height = width*9/16` → 「按真实宽高比」红；`top=0` → 「顶部留边距」红。
- `AudioPlaybackWatchTest`：删掉 `packets <= 0` 分支 → 「一个包都没收到」红；`graceMs=0` → 「宽限期内不报错」红；`stallMs` 边界调 1ms → 「停住」红。
- `MediaSwitchTest`（新两条）：`noteProblem` 不写进 `hint()` → 「开着但没有数据」红；把被拒文案改回 `被控端 → 直连` → 路径断言红。
- 配对码：把 `isValid` 改回「6 或 8 位」→ 三端向量用例红（本轮就是这么红的：7 位/下划线/全角数字从反例变成合法，四处一起改）。

## 4. DEFERRED（真机由 Captain 做）

- **真机上的摄像头画面**：模拟机只证明「帧到、解码、上屏、可关」。真手机上的 MediaCodec 与 SurfaceView 时序未验。
- **真机上的声音**：模拟机没有声卡输出，验收口径是「解码后 PCM 的 played 帧数与抖动水位 + AudioTrack 建成」，不是「听得见」。
- **Windows 真摄像头 / 真麦克风**（`--allow-camera` / `--allow-audio` 不加 synthetic）：本轮只读了代码，自动化一律合成源（不拍用户房间、不录系统声音）。
- **桌面端设置页改配对码后的实际注册**：Dart 单测覆盖「6 位以上即写盘」，真宿主注册未在本轮跑（服务端仍 0.4.1 那台）。

三步手工验法（用户自己做）：
1. 桌面端「设置 → 通用 → 媒体支持」打开「允许主控端查看本机摄像头」与「允许主控端听本机麦克风」，然后**重新点一次「允许被控」**（正在跑的宿主仍按启动时的授权执行）。
2. 手机连上后点底栏「摄像头」：右上角应出现小窗并在动；点小窗的 × 或再点底栏那一枚应关闭，且电脑端宿主流里出现 `camera_stop`。
3. 点底栏「声音」：应能听到电脑端麦克风（合成音时是 440Hz 单音）；听不到时点底栏那一枚，小字/无障碍文案里应有一句具体原因（没收到包 / 一帧没播出去 / 停了几秒）。

## 5. 数字（本轮实测，分支自报）

- Android：`./gradlew :app:testDebugUnitTest --rerun-tasks` → **1344 / 0 失败 / 3 跳过**（基线 1329/0/3，只升不降）。
- 原生：`ctest --test-dir build/ci/common-mingw-debug` → **87/87**；MSVC `win_media` 构建零告警（`D:/CapyData/build/nycd198-host`）。
- Go：`go vet ./...` 干净，`go test ./... -count=1` 全绿（含 `registry`、`test/qa`、`test/e2e`）。
- Flutter：`analyze` 零问题；`test -j 1` → **793 通过 / 2 跳过**。
- 门禁 `tools/ci/runall.py`：**10/10**；`--selftest` **44/44**；`gen.py --check` 12 个文件最新（schema_rev=25）。
- dup：**22054 / cap 22391，余量 337**（改前 21962/377；cap 公式未改，`dup_baseline.json` 按实测重签，`input_digest=71e04e3fa6e0`）。
- `boundary`：`native/win_media` **15047/15100** 未动（本轮没有在 win_media 加代码），`apps/android/app/src/main` 14703。

## 6. 三问（每处增删一行）

- 摄像头画中画（新增视图 + 几何 + 第二个解码器）：必须=是；客户需要=是；缺了达不到要求=是。
- `AudioPlaybackWatch` + `audio_diag`（新增判据与日志）：必须=是；客户需要=是；缺了达不到要求=是。
- 媒体节拍不再在首帧后取消（删一行）：必须=是（它是读数与兜底的唯一驱动）；客户需要=是；缺了达不到要求=是。
- 被拒文案改真实路径（改文案）：必须=是；客户需要=是；缺了达不到要求=是。
- `--help` 两行（新增）：必须=是（否则开关查不到）；客户需要=是；缺了达不到要求=否（不影响运行，但影响可发现性）。
- `camera_state` 去重（拆 report/publish）：必须=是（一条状态=一次状态变化）；客户需要=否；缺了达不到要求=否。
- 配对码统一（改四处判据 + 向量）：必须=是（用户明令）；客户需要=是；缺了达不到要求=是。
- `VideoDecoder.hintWidth/hintHeight`（新增参数，默认值不变）：必须=是（否则 4:3 被摆成 16:9）；客户需要=是；缺了达不到要求=否。
