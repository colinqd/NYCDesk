# NYCD-256 摄像头在推流但主控端无图像（每流独立的 CSD + IDR）

PR：[colinqd/nycdesk#47](https://github.com/colinqd/NYCDesk/pull/47)，base `main`（`8845f492e`），head `a99a129fe818990932b65f47a3b1372cfc25f14f`，分支 `capy/csdidr-nycd-256`。

## 1. 现场与证据（谁断的）

用户 2026-12-14：被控端摄像头灯亮；宿主日志

```
camera_live fps=15.0 kbps=820.6 target_fps=15 target_kbps=800 queued_bytes=0 dropped_stale=0 send_failures=0 state=Streaming
camera_tx frames=… keyframes=… dropped_stale=0 send_failures=0 state=Stopped
```

桌面那一路正常，摄像头窗口没有任何图像。

**第一步先证伪「帧根本没到」**（宿主当时还在跑，用发行版 CLI 客户端连它，不动宿主）：

```
$ nycdesk_client.exe --host 127.0.0.1 --port 7812 --code 123695 --peer-tls-pin e643eea7… \
      --camera --camera-frames 120 --save-camera-frame cam2.bmp
camera_state state=Streaming camera_id=8491f2589fe54cf5 … 640x480 fps=15 kbps=800
camera_rx frames=120 bytes=645279 first_frame_ms=380 decode_errors=0 state=Streaming width=640 height=480
```

宿主侧同一场：`camera_tx frames=121 bytes=663020 keyframes=5`。

结论（可复现，`cam2.bmp` 1.2 MB = 解出来的像素）：

- 摄像头码流**在发**、`stream_id=1` 对、关键帧位带上了、每 30 帧左右一颗 IDR（121 帧 / 5 颗）、
  SPS/PPS 在带内 —— 否则原生解码器一个输出都不会有；
- **断点不在宿主发送侧，也不在「帧没到」**。

**用户那场失败会话的主控端身份**（同一台机器的 `%LOCALAPPDATA%\NYCDesk\host-20261214-073357.log`）：

```
relay_grant role=host session=android-1797204990858 …
srp_ok method=srp6a group=rfc5054-2048 role=host peer=nycdesk-android
```

⇒ 失败的是 **Android 主控端**。（桌面 client 与 CLI 共用 `client_runner.cpp` 的同一条接收/解码路径，
已被上面那次实测覆盖。）

## 2. 根因

一条视频流能出画面，等价于**这块解码器**手上有 CSD（SPS/PPS）且收到过一颗 IDR。桌面与摄像头是
两个编码器、两条参考链、两块解码器，而这条链上有三跳被写成了「两路共用一份」：

1. **宿主的按需 IDR 不分派流号** —— `native/common/src/session/host_runner.cpp` 的
   `SetKeyframeRequestHandler`（改前）只读 `reason`/`frame_id`，一律调
   `request_idr_gated(...)` → 桌面编码器。主控端为摄像头要一颗 IDR，换回来的是一颗 1080p
   **桌面** IDR：桌面白吃一颗大包，摄像头照旧冻着。红测把这条钉成了数字：
   `desktop_after=2, desktop_before=1`（那一颗请求落在了桌面那颗编码器上）。
2. **新建的摄像头编码器不要 IDR** —— `ensure_camera_encoder`（改前）建完编码器就返回，第一包
   是不是 IDR 全凭编码器自觉。主控端的摄像头解码器是**新建**的（手上没有参考帧），
   而「等下一个 GOP」在摄像头上是 2 秒 —— 现场是等不到。
3. **Android 主控端的那一路缺自己的三件套**：
   - `MainActivity.launchCameraDecoder` 不传 `withParameterSets`（摄像头解码器**没有 CSD**），
     也不传 `onWaitingForIdr`（解码闸门等 IDR 时**永远不问**对端）；
   - `SessionClient.requestKeyframe` 不带 `stream_id`，`KeyframeResync` 两条流**共用一份**限频窗口；
   - `SessionClient.onKeyframeDropped` 对摄像头这一路**刻意压着不发**（注释原文：「等宿主按
     `stream_id` 分派之后再打开」）—— 宿主不分派 + 客户端不发，两头合起来就是死锁；
   - `MainActivity.onCameraFrame` 按「画面层小窗可见」分发帧，而自 COL-273 起控制页预览是
     **另一块 Surface**：用户在看控制页时，帧被整条丢掉（宿主 fps=15、这边一个输入都没进解码器）。

### 为什么以前没发现

- 2026-12-09 那次验收走的是「画面层小窗 + 刚打开摄像头」：解码器与编码器同时新建，编码器第一包
  天然是 IDR，共用一份在那条路上看不出问题；
- COL-273（2026-12-12，控制页也能看摄像头）之后帧从**另一块** Surface 进来，而分发判据没跟着走；
- 宿主每次建编码器恰好从 IDR 起步，所以「请求落错编码器」只在摄像头断过参考链（换 Surface、
  关掉再开）时才致命；
- 现成的读数全在宿主侧（`camera_live` / `camera_tx`），主控端「有没有 CSD / 有没有请求 IDR」
  一条断言都没有 —— 症状就只能靠人眼描述「没有图像」。

## 3. 修法（能删就删，不留开关）

**宿主** `native/common/src/session/host_runner.cpp`

- `SetKeyframeRequestHandler` 按 `request.stream_id` 分派：`0` → 桌面（行为逐字节不变），
  `1` → 新增的 `request_camera_idr_gated`。
- 摄像头那一路有**自己**的一份 IDR 账（`camera_last_on_demand_us` / `camera_idr_tx_frame` /
  `camera_keyframe_forces` / `camera_keyframe_suppressed` / `camera_forced_keyframe_pending`），
  判据仍复用纯函数 `media::DecideIdrRequest`：一颗给 A 要的 IDR 不再吃掉 B 的 500 ms 合并窗口。
  摄像头没有 `video_feedback`，判据落在「没有证据」那一侧（1 秒一次、不按帧数退避）；
  `Recovery`（对端明说没有参考帧）直通。
- `ensure_camera_encoder` 建成即 `RequestKeyframe()`（新编码器第一包必须是 IDR）。
- 取证：`camera_keyframe_force stream=1 …` / `camera_keyframe_idr stream=1 …` /
  `camera_keyframe_suppressed stream=1 …`；`camera_tx` 行末尾追加 `forced_idr=` /
  `gate_suppressed=`（既有字段与 `state=` 的位置都不动）。

**Android** `apps/android/app`

- `SessionClient`：`cameraParameterSets`（每流一份参数集，从摄像头那一路的整帧里学）、
  `cameraKeyframeResync`（每流一份限频）、`onCameraWaitingForIdr()`、
  `requestKeyframe(reason, streamId)`、`sendKeyframeRequest(…, streamId)`；
  `onKeyframeDropped` 删掉摄像头那一路的提前返回（宿主已经按流分派，压着不发只剩下死锁）。
- `MainActivity`：`onCameraFrame` 不再按面板可见性分发（交给当前绑定的解码器，没有就是 null）；
  摄像头解码器 `withParameterSets(session.cameraSets)` + `onWaitingForIdr = { session?.onCameraWaitingForIdr() }`。

**文档** `docs/session-channels.md` §6.2「每一路视频流各自的 CSD 与 IDR」：把这张对照表
（编码器 / IDR 账 / 落点 / 参数集 / 限频，以及「共用的后果」）写下来。

协议不用改：`session.keyframe_request.stream_id` 早就在（`protocol/schema/protocol.toml:691`），
`schema_rev` 保持 30。

## 4. 先红后绿

宿主（`viewport_ack_truth_tests`：真 `RunHost` + 合成摄像头 + 按**编码器输入几何**分账的记录型编码器）

```
[ RUN      ] camera_encoder_is_asked_for_its_own_idr
  FAIL …tests/native/viewport_ack_truth_test.cpp:1565 CHECK 失败: camera_requests >= 1
[  FAILED  ] camera_encoder_is_asked_for_its_own_idr（1 处断言失败）

[ RUN      ] keyframe_request_stream1_reaches_camera_encoder
  FAIL …tests/native/viewport_ack_truth_test.cpp:1625 CHECK 失败: camera_requested
  FAIL …tests/native/viewport_ack_truth_test.cpp:1628 CHECK_EQ 失败:
        static_cast<int>(desktop_after) == static_cast<int>(desktop_before)，实际 2，期望 1
[  FAILED  ] keyframe_request_stream1_reaches_camera_encoder（2 处断言失败）
```

修好之后：

```
[       OK ] camera_encoder_is_asked_for_its_own_idr
用例 1 个，失败 0 个，断言失败 0 处
[       OK ] keyframe_request_stream1_reaches_camera_encoder
用例 1 个，失败 0 个，断言失败 0 处
```

Android（`SessionKeyframeReasonTest`，把 `onKeyframeDropped` 还原成改前的「不发光」跑出来）：

```
SessionKeyframeReasonTest > 摄像头流丢了关键帧时必须为这一路要 IDR（stream_id=1） FAILED
    java.lang.AssertionError at SessionKeyframeReasonTest.kt:94
4 tests completed, 1 failed
```

修好后 4/4 通过。

## 5. 验证

| 项 | 结果 |
|---|---|
| MinGW ctest（`build/ci/common-mingw-debug`） | **100/100 通过**（173 s） |
| Android 单测（`:app:testDebugUnitTest --rerun-tasks`） | **1550 用例 / 0 失败 / 3 跳过**（4m36s） |
| 门禁 `runall` | **11/11 PASS**；dup ratio=0.014691（阈值 0.03，headroom=521，input_digest=`a0a47917bf07`）；boundary violations=0；contract 30 checks / schema_rev 30；semantic 44 对 0 漂移 |
| 门禁 `--selftest` | **67/67 DETECTED → OK** |
| `docs_drift` | 0 drift / 37 文件 |
| `gen.py --check` | 12 文件 up to date（schema_rev=30, messages=64, errors=42） |
| `ruff check tools/ci` | 全过 |
| Flutter（`apps/desktop_ui`） | `flutter analyze` **No issues found**；`flutter test -j 1` **886 通过 / 2 跳过**（4m26s） |
| 端到端（改动前的发行版宿主 + 发行版 CLI 客户端） | `camera_rx frames=120 … decode_errors=0`，`camera_tx frames=121 keyframes=5` |

## 6. 没做到 / DEFERRED

- **真机复验 DEFERRED**：需要把新宿主 + 新 APK 装到两端、由用户点一次摄像头。本机宿主是 Captain
  起的那一个（`C:\Users\DHL\AppData\Local\Programs\NYCDesk\nycdesk_host.exe`，PID 25876），
  我没有换；手机不在本机（`adb devices` 为空）。
- 用户在 Android 上看到的具体是哪一句文案（`camera_no_frame … assembled_frames=… decoder=…`）
  这次没取到（`adb` 无设备）。三处缺口已经一次性补齐，所以不需要靠那一行再定位；但要**证明**
  用户那头好起来，仍然只能靠装新版后点一次。

## 7. 三问

1. **根因真的在这里吗？** 是。红测第二处 `desktop_after=2, desktop_before=1` 直接量到「为摄像头
   要的 IDR 打到了桌面编码器上」；客户端那半边的红测量到「摄像头丢关键帧时线上一条请求都没有」。
   两侧都不是日志推断，是断言失败的具体数字。
2. **还有别处共用一份吗？** 查过并确认：组帧器（`frame_assembler.cpp` / Kotlin `VideoFrameAssembler`）
   本来就是每流一份；接收计数（`VideoReceiver::StreamSlots`）每流一份；`client_runner.cpp` 的
   摄像头解码器与计数本来就是独立的；`decoder_mf` 每个实例一份。剩下的共用项是**限频窗口**
   （本次改成每流一份）与**宿主 `video_feedback`**（只报桌面 —— 摄像头那一路因此走「没有证据」
   分支，这是有意的取舍，写在 `request_camera_idr_gated` 的注释里）。
3. **谁还受影响？** 老宿主（不会按 `stream_id` 分派的版本）× 新 Android：客户端会多发一条
   `stream_id=1` 的请求，老宿主仍落到桌面编码器 —— 行为与改前一致（不更糟）；新宿主 × 老 Android：
   老客户端不发摄像头请求，靠「建编码器即要 IDR」那一跳拿首帧，也比改前好。
