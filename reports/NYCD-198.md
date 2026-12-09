# NYCD-198 Android 主控端 × Windows 被控端：摄像头与声音

分支 `nycd198`（从 main `f8e08033`），head `59200922`。两个提交：`503f2d1e`（摄像头/声音）、`59200922`（配对码统一，用户当日追加）。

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
