# P1-5 媒体链路 E2E：loopback 真进程闭环（E3 证据）

范围：把「宿主捕获/激励图 → H.264 编码 → 分片发送 → 主控收包 → 组帧 → 解码 → 落盘/画质比对」
接进真实 TCP loopback 会话，用两个真进程（`nycdesk_host.exe` + `nycdesk_client.exe`）跑通，
并对 host/client 的 stdout 逐条断言。

本轮不引入 socket 之外的任何新依赖；组帧一律复用 common 的 `FrameAssembler`，
画质公式一律复用 `media/quality.hpp`（探针与会话端同口径，不允许两套实现）。

## 1. E3 判据对照

任务书 `DOC/plan/P1-implementation-tasks.md` 的 E3 原文：

> 帧数 ≥ 55/60s，且**注入已知图案后 SSIM ≥ 0.9 或奇偶帧差异达标**；
> `non_black_ratio` 仅作辅助（黑壁纸桌面会低至 0.06，不能单独判黑，A2）。

| 判据 | 本轮实测 | 结论 |
|---|---|---|
| 帧数 ≥ 55/60s | `video_rx frames=60`（host 侧 `video_tx frames=60`） | PASS |
| 注入已知图案后 SSIM ≥ 0.9 | 注入 `pattern.bmp`，`video_quality ssim_y=0.9986` | PASS |
| `non_black_ratio` 仅辅助 | `non_black_ratio=1.0000`（未单独作为判据） | 辅助 |
| 视频经真实会话链路（非进程内直通） | host 走 `Channel::SendMessage` 分片，client 走 `Channel::PollMessage` 收包 | PASS |
| 落盘可打开 | `build/p1-media/rx.bmp` 存在（1920×1080，8,294,454 字节） | PASS |

E3 的 `--save-frame` + `--frames 60` 入口与本轮新增参数一致；SSIM 判据与 A2 裁决一致（见 §5）。

## 2. 文件清单

### 2.1 新增

| 文件 | 作用 |
|---|---|
| `native/common/include/nycdesk/media/video_wire.hpp` | `LooksLikeMediaPacket` / `SendEncodedFrame` / `VideoRecvStats` / `VideoReceiver` 声明 |
| `native/common/src/media/video_wire.cpp` | 分片发送、Busy 有限重试、收包 → 组帧薄封装 |
| `native/common/include/nycdesk/media/bmp.hpp` | `ReadBmpBgra32` / `WriteBmpBgra32` 声明 |
| `native/common/src/media/bmp.cpp` | 纯标准库 BMP 读写（24/32bpp、bottom-up/top-down） |
| `native/common/include/nycdesk/media/quality.hpp` | `YPlaneQuality` / `AccumulateYPlane` / `PsnrY` / `SsimY` / `NonBlackRatioY` |
| `native/common/src/media/quality.cpp` | 与探针同公式（全局 MSE；8×8 块 SSIM；非黑阈值 24） |
| `tests/native/video_wire_test.cpp` | 5 个用例：包判别、3 片头字段、空包拒绝、发送→接收回环、非媒体/空载荷统计 |
| `tests/native/quality_test.cpp` | 4 个用例：全同、全黑、单点误差公式、stride 生效 |
| `tools/test/smoke-video-e2e.ps1` | 真进程 E2E 冒烟脚本（纯 ASCII，`System.Diagnostics.Process` 重定向） |
| `reports/stage-p1-media-e2e.md` | 本文件 |

### 2.2 修改

- `native/common/include/nycdesk/session/host_runner.hpp`
  - `HostConfig` 新增 `bool video; uint16 video_fps; uint32 video_bitrate_kbps; uint32 video_frames;
    std::string stimulus_bmp; uint16 display_id; media::CaptureBackend* capture; CaptureLevel capture_preferred;`
- `native/common/src/session/host_runner.cpp`
  - 视频准备：读 `stimulus_bmp`（`ReadBmpBgra32` 一次缓存）/ `capture->Init(CaptureRequest)` /
    `CreateVideoEncoder`；失败只降级不崩（置 `capture_degraded`）。
  - 启动行：`host_state capture_level=<name> capture_degraded=<0|1> encoder=<mf_software|none>`。
  - `drain_encoded`：`TakePacket` → `SendEncodedFrame`，统计 `video_tx`，达到 `video_frames` 打印并停发。
  - `pump_video`：按 `fps` 取帧（激励图每帧复用 / 真实捕获 `Acquire`+`Release`），尺寸变化时 `Configure`，
    `Encode` Busy 时 drain + 1ms 重试。
  - 主循环：`(void)channel->Tick(now_ms); pump_video();`
- `native/common/include/nycdesk/session/client_runner.hpp`
  - `ClientConfig` 新增 `frames` / `save_frame` / `save_frame_last` / `reference_bmp`。
- `native/common/src/session/client_runner.cpp`
  - 新增 `RunVideoClient`：等连接 → 建解码器 → 读参考 BMP 转 NV12 →
    `PollMessage` → `LooksLikeMediaPacket` → `VideoReceiver.Push` → `TakeFrame` → `VideoDecoder::Decode`
    → `TakeFrame` → 质量累加/首帧或末帧缓存 → `Flush` → 打印 `video_rx` / `video_quality` → 发 `Bye{video_done}`
    → `Close`。
  - `RunClient` 在超长消息分支后：`if (config.frames > 0) return RunVideoClient(...);`
  - 参考图尺寸与解码帧不一致 → `InvalidArgument` 并打印原因；非 NV12 → `NotSupported`。
- `native/host/main.cpp`
  - 新增 `--video / --fps / --bitrate / --frames / --stimulus-bmp / --display / --capture`；
    仅 `--video` 时创建并 `Init` 媒体引擎；`--stimulus-bmp` 时无需 MediaEngine（只编码）。
- `native/client/main.cpp`
  - 新增 `--frames / --save-frame / --save-frame-last / --reference-bmp`；usage 更新；`--save-frame` 变为真实落盘。
- `tests/hil/gcad0/probe/mf_decode_probe.cpp`
  - 删除本地 `MetricAccumulator`，改用 `media/quality.hpp`；`AccumulateFrame` 变薄委托。
- `tests/hil/gcad0/probe/bmp_io.hpp`
  - BMP 读写委托 `nycdesk/media/bmp.hpp`（保留宽字符路径与整文件 I/O），探针输出不变。

### 2.3 CMake 追加行（逐行 diff）

`native/common/CMakeLists.txt`（在 `src/media/bgra_to_nv12.cpp` 之后插入）：

```diff
   src/media/bgra_to_nv12.cpp
+  src/media/video_wire.cpp
+  src/media/bmp.cpp
+  src/media/quality.cpp
```

`native/win_media/CMakeLists.txt`（在 `src/crypto/pin_store.cpp` 之后插入）：

```diff
   ${NYCDESK_COMMON_DIR}/src/crypto/pin_store.cpp
+  # P1-5 会话端到端：媒体线上格式/BMP/画质指标；VideoReceiver 复用 FrameAssembler，
+  # 因此这里必须一并编入 frame_assembler.cpp（否则 host/client 链接缺符号）。
+  ${NYCDESK_COMMON_DIR}/src/frame_assembler.cpp
+  ${NYCDESK_COMMON_DIR}/src/media/video_wire.cpp
+  ${NYCDESK_COMMON_DIR}/src/media/bmp.cpp
+  ${NYCDESK_COMMON_DIR}/src/media/quality.cpp
```

`native/CMakeLists.txt`（单测源与 CTest 套件）：

```diff
   ${NYCDESK_TEST_DIR}/keymap_test.cpp
+  ${NYCDESK_TEST_DIR}/video_wire_test.cpp
+  ${NYCDESK_TEST_DIR}/quality_test.cpp
```

```diff
     keymap
+    video_wire
+    quality
   )
   add_test(NAME ${suite} COMMAND nycdesk_tests --filter=${suite})
```

> 额外项说明：`native/win_media/CMakeLists.txt` 除 3 个新 `.cpp` 外还加了 `frame_assembler.cpp`。
> 原因：`VideoReceiver` 内部持有 `FrameAssembler`（禁止重写组帧），而 win_media 的 `nycdesk_common`
> 此前没有编入该 TU；不加会直接链接失败（未解析符号）。这不是重构，是必要的链接依赖。

## 3. 构建与门禁原始输出

### 3.1 MinGW/GCC（`build/native`）

```
$ cmake --build build/native
[1/10] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/media/quality.cpp.obj
[2/10] Building CXX object CMakeFiles/nycdesk_tests.dir/D_/MyProg/NYCDesk/tests/native/quality_test.cpp.obj
[3/10] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/media/bmp.cpp.obj
[4/10] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/media/video_wire.cpp.obj
[5/10] Building CXX object CMakeFiles/nycdesk_tests.dir/D_/MyProg/NYCDesk/tests/native/video_wire_test.cpp.obj
[6/10] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/session/host_runner.cpp.obj
[7/10] Building CXX object common/CMakeFiles/nycdesk_common.dir/src/session/client_runner.cpp.obj
[8/10] Linking CXX static library common\libnycdesk_common.a
[9/10] Linking CXX executable nycdesk_interop.exe
[10/10] Linking CXX executable nycdesk_tests.exe
```

```
$ ctest --test-dir build/native --output-on-failure
...
21/23 Test #21: video_wire .......................   Passed    0.01 sec
22/23 Test #22: quality ..........................   Passed    0.01 sec
23/23 Test #23: all_suites .......................   Passed    2.21 sec

100% tests passed, 0 tests failed out of 23
```

### 3.2 MSVC（`build/win_media`，`/W4 /WX /permissive- /utf-8`）

```
$ cmake --build build/win_media        # DevShell -arch=x64
[1/15] Building CXX object CMakeFiles\nycdesk_common.dir\...\media\quality.cpp.obj
[2/15] Building CXX object CMakeFiles\nycdesk_host.dir\...\host\main.cpp.obj
[3/15] Building CXX object CMakeFiles\nycdesk_common.dir\...\media\bmp.cpp.obj
[4/15] Building CXX object CMakeFiles\nycdesk_common.dir\...\media\video_wire.cpp.obj
[5/15] Building CXX object CMakeFiles\mf_encode_probe.dir\...\mf_encode_probe.cpp.obj
[6/15] Building CXX object CMakeFiles\mf_decode_probe.dir\...\mf_decode_probe.cpp.obj
[7/15] Building CXX object CMakeFiles\win_capture_probe.dir\...\win_capture_probe.cpp.obj
[8/15] Building CXX object CMakeFiles\nycdesk_common.dir\...\session\host_runner.cpp.obj
[9/15] Building CXX object CMakeFiles\nycdesk_common.dir\...\session\client_runner.cpp.obj
[10/15] Linking CXX static library nycdesk_common.lib
[11/15] Linking CXX executable mf_encode_probe.exe
[12/15] Linking CXX executable mf_decode_probe.exe
[13/15] Linking CXX executable nycdesk_client.exe
[14/15] Linking CXX executable win_capture_probe.exe
[15/15] Linking CXX executable nycdesk_host.exe
```

零告警（`/WX` 下任何告警都会中断构建）。

### 3.3 CI 门禁

```
$ python tools/ci/dupcheck.py
PASS dup ratio=1.5388% (dup 3400/220947 tokens, 152 files, threshold 3.00%, abs 3400/4000 headroom=600)

$ python tools/ci/boundary_check.py
PASS boundary files=12 violations=0 platform_loc={'native/win_media': 3488, 'native/linux_media': 0, 'apps/android/android': 0}
```

### 3.4 探针回归（画质口径未漂移）

`mf_encode_probe`（60 帧 → Annex-B，与上一轮逐字节一致）：

```
{"frames":60,"bytes":274471,"nals":726,"vcl":660,"keyframes":2,"first_has_sps_pps":true,"avg_bytes_per_frame":4575,"ok":true}
SHA256 D786ACE35CE99BD2C08EEE737F19D2B98C5D8AB2FE8C0A95F59229B0BEBD3A2C
文件长度 274471
```

`mf_decode_probe`（BMP/quality 改为产品库后数值不变）：

```
{"frames":60,"bytes_in":274471,"decode_errors":0,"avg_ms_per_frame":15.573,"non_black_ratio":1.0000,"psnr_y_db":56.35,"ssim_y":0.9987,"ok":true}
```

与任务要求的 `56.35 / 0.9987` 完全一致（不是 ±0.01% 以内，是逐位相同）。

## 4. smoke 脚本原始输出（逐条 PASS）

命令：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\test\smoke-video-e2e.ps1
```

```text
== reusing stimulus BMP D:\MyProg\NYCDesk\build\p1-media\pattern.bmp ==
== host port 60755 ==

---- host stdout ----
port=60755
host_state capture_level=none capture_degraded=0 encoder=mf_software
video_tx frames=60 bytes=241463 keyframes=2
input_stats applied=1 dropped_stale=0 merged_moves=0 rejected=0 release_all=1

---- host stderr ----
host: 已释放全部注入键（收到 Bye）

---- client stdout ----
video_rx frames=60 bytes=241463 fps=31.1 keyframes=2 dropped=0
video_quality psnr_y_db=56.11 ssim_y=0.9986 non_black_ratio=1.0000


PASS  client_exit_0  exit=0
PASS  frames_ge_55  frames=60
PASS  ssim_ge_0.90  ssim_y=0.9986
PASS  psnr_ge_35  psnr_y_db=56.11
PASS  dropped_le_5  dropped=0
PASS  host_printed_video_tx
PASS  saved_frame_exists  D:\MyProg\NYCDesk\build\p1-media\rx.bmp
PASS  non_black_ratio_gt_0.5  non_black_ratio=1

RESULT: ALL PASS
```

脚本做的事：

1. 复用/生成 `build\p1-media\pattern.bmp`（`mf_encode_probe --make-bmp`）。
2. 起 host：`--listen 127.0.0.1:0 --print-port --video --fps 30 --bitrate 8000 --frames 60 --stimulus-bmp ...`，
   读第一行 `port=`。
3. 起 client：`--frames 60 --save-frame rx.bmp --reference-bmp pattern.bmp`。
4. 用 `System.Diagnostics.Process` 重定向（PS 5.1 的 `Start-Process -RedirectStandardOutput`
   拿不到子进程 `ExitCode`，会误判），断言后打印原始输出与 PASS/FAIL，退出码 0/1/2。

关键点：`host_state capture_level=none` 是**预期**的——本轮走 `--stimulus-bmp`，不初始化捕获，
但仍走真实「编码 → 分片 → 通道 → 收包 → 组帧 → 解码」链路。真实捕获路径见 §6 缺口。

## 5. 与 A2 裁决对照

A2 的结论：E3 不能只靠 `non_black_ratio > 0.5`，必须用「已知图案注入 + SSIM/图案比对」，
因为黑壁纸桌面的 `non_black_ratio` 实测可低至 0.0655，但画面真实。

本轮执行：

- 判据采用 SSIM（`ssim_y >= 0.90`）为主，`non_black_ratio` 仅作辅助（脚本里阈值 0.5 仅防止
  「解码全黑却因 SSIM 自比 1.0 通过」的退化解，与 A2 不冲突）。
- 注入 `pattern.bmp`（探针同源图案），SSIM 0.9986，PSNR 56.11 dB，远高于判据。
- 与离线探针（56.35 / 0.9987）的差异来自会话链路的时间戳/编码节奏，量级可忽略。

## 6. 缺口（显式未验证项）

1. **真实桌面捕获未在 E2E 中验证**：本轮 E2E 用 `--stimulus-bmp` 注入已知图案，证明的是
   「编码 → 分片 → 传输 → 组帧 → 解码 → 质量」链路；`--video` 且不带 `--stimulus-bmp` 时
   走 `CaptureBackend`（WGC/DXGI/GDI），代码路径已实现并有降级分支，但没有在真实桌面上跑本轮 smoke。
2. **E5 未在 Win10 1809 验证**：目标机 `.92`（17763）上 WGC 显示器捕获 `NotSupported`，
   按 A3 应自动降级并置 `capture_degraded=true`。本轮 `capture_degraded` 只在脚本可观测的
   启动行暴露，未在 1809 目标机复跑「WGC 失败 → 降级 → 画面仍可见」。
3. **跨机 LAN**：本轮只跑 loopback；A4 要求的「一次 LAN 双机同项复跑」不在本轮范围。
4. **长稳**：E6（30 分钟）未跑；`pump_video` 在视频模式下没有额外 sleep（按帧间隔节流），
   长稳下的 CPU/RSS 曲线未测。

以上缺口均已在本文件显式登记，避免把「loopback + 注入图案」当成「真实捕获 + 目标机」已通过。

## 7. E5 本机真实捕获：GDI 阶梯降级（2026-11-23 补跑，已闭环）

### 7.1 缺陷与修复

原 `host_runner` 只按 `capture_preferred` 调一次 `capture->Init()`，本机 WGC/DXGI 均
`NotSupported` 时直接落 `capture_level=none`，客户端 0 帧。按 A3 改为「先探测后降级」：

- 顺序 `WgcDisplay → DxgiDuplication → WgcWindow → GdiDesktop`，首个 `Init` 成功即采用；
- 成功级别低于首选时置 `capture_degraded=1`，并在 stderr 打印 `捕获降级 wgc → gdi`；
- `--capture <level>` 为强制模式（`capture_forced`），只试该级别、失败即整体降级，不偷偷换后端。

同时修复一个被激励图 E2E 掩盖的媒体缺陷：`VideoReceiver` 原用 `FrameAssembler` 默认
`max_fragments=64`（76.8KB）。真实桌面 1080p 的首个 IDR 超过该上限，整帧判 `Overflow`
丢弃，后续 P 帧失去参考 → 现象为 `frames=0 / decode_errors=0 / assemble_errors` 暴涨。
媒体路径改为 `max_fragments=2048`（≈2.4MB，覆盖 8Mbps/2s GOP 上限），并补回归用例
`video_wire_receiver_assembles_large_keyframe`（100 片 / 120KB）。

### 7.2 原始证据（loopback，无 `--stimulus-bmp`）

host：

```
port=54365
host_state capture_level=gdi capture_degraded=1 encoder=mf_software
video_tx frames=90 bytes=534014 keyframes=3
host: 捕获级别 wgc 初始化失败（NotSupported）
host: 捕获级别 dxgi 初始化失败（NotSupported）
host: 捕获级别 wgc_window 初始化失败（InvalidArgument）
host: 捕获降级 wgc → gdi
```

client（`--frames 90 --save-frame build\p1-media\capture-e2e\rt90.bmp`，exit 0）：

```
video_rx frames=90 bytes=534014 fps=28.2 keyframes=3 dropped=0 decode_errors=0 assemble_errors=0
saved rt90.bmp w=1920 h=-1080 bytes=8294454
```

对照轮（同尺寸 1920×1080 `--stimulus-bmp`）同样 30/30、`dropped=0`，确认差异来自捕获内容
（首帧 IDR 大小）而非链路。

### 7.3 回归

- `ctest`（MinGW）：**23/23 PASS**（含新增大关键帧用例）。
- `python tools/ci/runall.py`：dup `3400/4000`、boundary `violations=0`、contract 21、
  secret 0、metrics reuse 0.8352 —— **5 道全 PASS**。

### 7.4 仍未验证（不掩盖）

- `.92`（Win10 1809）上的同项复跑：属 A4 LAN 轮，不在本节。
- 锁屏 / 全屏独占下的黑帧阶梯切换（`CaptureLadder` 运行期判定）本轮未触发。
