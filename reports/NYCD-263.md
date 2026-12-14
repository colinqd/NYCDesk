# NYCD-263 摄像头播放画布：留「文件」下面那块，删掉浮动小窗，修好「渲染了但看不见」

线程：NYCD-263（jam_01M9S126D7CDWT4P8MRD9SEAEP）· 分支 `fix/camera-view-wiring` · base `main 5a301fcf0`

## Outcome

用户 2026-12-14 口径（Captain 01:26 更正）：**要用的播放画布是控制页「文件互传」那一行下面那块**；
查清「是否在别的地方也在播放」，把错的删掉、帧接回留下的那块。

- 摄像头播放面全仓只有三处（表见下）：Android 控制页画布（**留下，且成为唯一一块**）、
  Android 画面页浮动小窗（**整段删除**）、桌面 `CameraWindow`（桌面唯一一块，保留）。
- 帧分发原本判「浮动小窗是否可见」（`cameraPanel.visibility`）—— 用另一个页面上的 View 决定
  这块画布有没有画面。改成只认「当前绑着解码器」，并抽成可 JVM 驱动的 `CameraPlayback`。
- **真机定案的呈现断点**：改前那块画布是 `SurfaceView`，住在控制页的 `ScrollView`/卡片里。
  `.217` 实测解码器已 `inputFps=11 outputFps=11 renderFps=11`（帧解出来也渲染了），屏幕上仍是纯黑 ——
  画面进了 SurfaceView 自己的窗口图层，没参与 view 树的合成。改成 `TextureView`（画面在 view 树里，
  跟着滚动/裁剪/圆角走）+ 按真实宽高比做 letterbox 变换。
- 首帧兜底从画面页节拍搬进画布自己的节拍：改前停在控制页时**一行日志都没有**。新增
  `camera_decoder_bind surface=<id> canvas=<id> delivered=<n> in=<n>`、`camera_no_frame … delivered=<n>`。

## 残留表：谁在渲染摄像头帧

| 实现 | 容器 / 挂载点 | 创建者 | 是否绑解码器 | 处置 |
|---|---|---|---|---|
| `MainActivity.buildControlCameraPreview` → `controlCameraSurface`（`MainActivity.kt:10046-10081` @5a301fcf0） | 控制页 `lanesCard`（通道卡，最后一行「文件互传」下面），`MATCH_PARENT × 200dp` | `buildControlPage`（`:9835`） | 是：`launchCameraDecoder`，与浮动小窗共用 `cameraDecoderSlot` | **保留**并成为唯一一块（改名 `buildCameraCanvas`，`SurfaceView` → `TextureView`） |
| `MainActivity.buildCameraPanel` → `cameraPanel` / `cameraSurface`（`:4774-4845`） | 画面页 `stage`（`:4629`），浮动 PiP，可拖动（`CameraDock`） | `buildSessionPane` | 是：`applyCameraPanel` → `launchCameraDecoder`，同一个 `cameraDecoderSlot` | **整段删除** |
| 桌面 `CameraWindow`（`apps/desktop_ui/lib/src/camera/camera_window.dart:188`） | 会话页 `Stack`（`session_shell_page.dart:1072`） | `SessionShellPage` | 是：共享纹理 `Texture(textureId:)`（`camera_window.dart:320`），由 `FfiCameraGateway` 建纹理 | 保留（桌面**唯一**一块，见文末「桌面为什么没这个问题」） |

## 第二条：浮窗（可拖动 / 可缩放 / 位置持久化）

用户 2026-12-14 随后追加：「显示画布不是浮动的可移动，也不能进行缩放，所以显示不全。」

- 入口仍在控制页通道卡的「摄像头」一行；画面改成**浮窗**，挂在 `sessionHost`（画面页与控制页的
  共同父容器）上，两页都能浮在上面。
- 拖动：画面或标题条上单指拖动（× 与「复位」是子 View，会先吃掉事件，不会被误拖）。
- 缩放：`ScaleGestureDetector` 双指 pinch，**只改宽度**，高度由画面比例推出 —— 所以缩放不改宽高比，
  画面永远是 letterbox（`CameraCanvasView.applyTransform`）。
- 上下限与夹取：`CameraWindowLayout`（纯几何，零 `android.*`）—— 最小 28% / 最大 92% 可视区宽度，
  拖动/缩放后一律夹回可视区。
- 持久化：位置与宽度按**可视区比例**存 `SharedPreferences`（`camera_window_x/y/w`），
  转屏/换分辨率仍成立；坏值（NaN/负/超界）由 `decode()` 兜回合法值。
- 「复位」按钮回到默认位置与大小；「×」= 关掉被控端摄像头（不是"收起窗口"：画面没了但摄像头
  还亮着是最坏的状态），关掉后 `applyCameraWindow` 走 `cameraPlayback.release()`，SurfaceTexture
  销毁时再按身份拆一次 —— 不残留绑定。
- 红→绿（`CameraWindowPlaceTest`，实现前把模型落成「固定卡片」语义：拖不动、缩放无效、不持久化）：
  ```
  CameraWindowPlaceTest > 持久化的比例能原样读回而坏值退回默认 FAILED
      java.lang.AssertionError at CameraWindowPlaceTest.kt:80
  CameraWindowPlaceTest > 拖动改变位置且永远留在可视区内 FAILED
      java.lang.AssertionError at CameraWindowPlaceTest.kt:31
  4 tests completed, 4 failed
  ```
  实现后 4/4 绿（拖动真的动了、pinch 后画面仍是 4:3、越界被拉回、坏值兜住）。

## 第三条：延迟（先量再改）

- 客户端补 `LatencyMeter`（`media/LatencyMeter.kt`）：每一帧「进解码队列 → 上屏」的耗时，
  每 60 帧打一行 `camera_latency p50=…ms p95=…ms n=…`（`VideoDecoder` 的 `render diag` 行里，
  摄像头解码器带 `label=camera`，桌面流带 `video`）。样本 < 5 不给分位数；没有配对提交时间的
  输出不编数。
- 已有读数保留：`render diag rendered=/queued=/inputs=`（正文里就是队列深度），
  以及系统侧 `c2.mtk.avc.decoder [640*480] inputFps / outputFps / renderFps / discardFps`。
- **改动前数字**：真机日志里只有系统读数（`inputFps=1…12`、`renderFps` 同步），没有客户端分位数 ——
  这正是这轮补它的理由。改动后数字要等新包在 `.217` 上跑一次，报告里如实补上。
- 宿主侧「采集 → 发送」这一段没有改（`native/win_media` 不在本线程文件集，且需要重编 + 重启宿主，
  宿主是 Captain 的地盘）；已把「先量后调」的判据写清：客户端 `queued` 深度涨 = 解码/上屏跟不上，
  `queued` 低而 `inputFps` 低 = 编码/网络瓶颈（宿主侧）。**没有证据之前不改任何参数**
  （640×480/15fps/800kbps、`mf_software` 全部保持原样）。

## 三问（Captain 01:53 收窄后的 a/b/c）

**a. `stream_id=1` 的解包入口有没有被「当前可见画面」的判据丢掉？**
没有。解包入口是 `SessionClient` 的读循环：`cameraAssembler.onPacket(...)` → `cameraFrames++` →
`onCameraFrame?.invoke(complete)`（`apps/android/app/src/main/java/com/nycdesk/app/net/SessionClient.kt:532-534`），
这里只有「是不是这一路流的包」，没有任何可见性判据。可见性判据在**消费端那一步**（MainActivity）：
改前是 `if (::cameraPanel.isInitialized && cameraPanel.visibility == View.VISIBLE) cameraDecoderSlot.current()?.submit(frame)`
（`MainActivity.kt:7975-7979` @5a301fcf0）。装上 #47 的 0.6.2 已经删掉这条判据，真机日志也证明
帧到了编解码器：`c2.mtk.avc.decoder [640*480] inputFps=11`。

**b. 摄像头解码器谁创建、在哪个生命周期 attach/detach？`720*1280` 那个是不是桌面流？**
`MainActivity.launchCameraDecoder(surface)`（`:4969` @5a301fcf0）创建 `VideoDecoder` 并绑进
`cameraDecoderSlot`；入口是画布的 `SurfaceHolder.Callback` 与 `applyControlCameraPreview`/`applyCameraPanel`；
拆解在 `surfaceDestroyed → releaseIf`、摄像头关 → `release()`、`onDestroy`。
**`c2.mtk.hevc.decoder [720*1280]` 不是摄像头**：桌面流走 `startVideoDecoder()` → `launchDecoder()` →
`videoPath`（`VideoReceivePath`）这一套，720×1280 正是手机上报的竖屏可视区；摄像头是 H.264 640×480
（宿主 `camera_encoder ok=1 size=640x480`），真机对应的是 `c2.mtk.avc.decoder [640*480]`。
Captain 抓到的那条 `inputFps=0` 是**桌面流解码器**的读数（或摄像头未开时的快照），不是摄像头的。

**c. socket → 会话 → 解码器之间有没有第二份队列 / 第二份「当前会话」指针？**
没有第二份摄像头队列：一路一个装配器（`SessionClient` 的 `cameraAssembler`/`assembler`）、一个
`onCameraFrame` 回调、一个 `cameraDecoderSlot`、一个 `session` 引用。这轮的病是**呈现层的重复**
（两块画布 + 按可见性挑一块），不是帧路径的重复。

## 为什么那块画布没有画面（按证据）

1. **宿主侧正常**（Captain 提供，`host-20261214-092930.log`）：
   `camera_request … 640x480 fps=15`、`camera_encoder ok=1 size=640x480 encoder=mf_software`、
   `camera_keyframe_force stream=1 reason=encoder_created`、`camera_keyframe_idr stream=1 forced=1`、
   `camera_tx frames=122 bytes=744392 keyframes=5 dropped_stale=0 send_failures=0 state=Streaming forced_idr=1 gate_suppressed=0`。
2. **手机侧帧到了、解了、也渲染了**（`.217`，只读 logcat，前台是 `com.nycdesk.app`）：
   ```
   12-14 09:52:18.770 9285 9285 I NycDeskMain: control_tap=camera phase=OFF desktop=false reason=-
   12-14 09:52:20.227 9285 2478 I NycDeskMain: camera_first_frame frames=2 size=640x480
   12-14 09:52:30.202 9285 9285 W OplusMediaMonitor: [0x…] c2.mtk.avc.decoder [640*480] inputFps=11, outputFps=11 renderFps=11, discardFps=0
   12-14 09:52:31.202 9285 9285 W OplusMediaMonitor: [0x…] c2.mtk.avc.decoder [640*480] inputFps=12, outputFps=12 renderFps=12, discardFps=0
   ```
   第二次复现（09:53:48 点、09:53:53 `camera_first_frame frames=1 size=640x480`）同样如此。
3. **断点在「渲染到 Surface」之后的那一跳**：帧进了 `cameraDecoderSlot` 绑的那块 Surface，而改前那块是
   `SurfaceView`（自己的窗口图层，不参与 view 树的裁剪/合成）。`renderFps=11` 而屏幕全黑，就是这个形状。
   附带证据：`camera_no_frame`/`camera_first_frame` 只在画面页的每秒节拍里跑，停在控制页时「没画面」
   连一行日志都没有 —— 这正是本轮把兜底搬进画布节拍、并加 `camera_decoder_bind` 的原因。
4. **修法**：画布改 `TextureView` + 真实宽高比 letterbox（`MainActivity.kt:4748` `buildCameraCanvas`、
   `:4795` `applyCameraTransform`）；解码器绑 `cameraCanvasSurface`（`:510`），
   `onCameraTextureDestroyed` 里按身份拆（`:4775`）；`camera_decoder_bind` 同时打 `surface` 与 `canvas`，
   下一次现场可以直接证明「绑的是画布那一块」。

## 交付过程中的一次自伤（必须写进报告）

第一版把画布从 `SurfaceView` 换成 `TextureView` 时，我保留了原来那句 `setBackgroundColor(...)`：
`TextureView` **不接受背景 drawable**（`TextureView.setBackgroundDrawable` 直接抛
`UnsupportedOperationException`）。它在 `onCreate → buildControlPage` 的建页路径上，于是
**整个 App 起不来**；用户看到的是「手机端打不开程序」，不是摄像头坏了。

- 真机崩溃栈（Captain 抓 `adb logcat -b crash`）：
  ```
  java.lang.UnsupportedOperationException: TextureView doesn't support displaying a background drawable
      at android.view.TextureView.setBackgroundDrawable(TextureView.java:441)
      at com.nycdesk.app.MainActivity.buildCameraCanvas(MainActivity.kt:4753)
      at com.nycdesk.app.MainActivity.buildControlPage(MainActivity.kt:9744)
      at com.nycdesk.app.MainActivity.onCreate(MainActivity.kt:1134)
  ```
- 修法：画布抽成 `view/CameraCanvasView.kt` —— 外层是带底色的 `FrameLayout`，`TextureView` 本体
  **不碰任何背景**；底色与占位归父容器。
- 补的测试：`view/CameraCanvasViewTest`（Robolectric）**构造一整块画布**，断言「构造不抛」+
  「`TextureView` 上没有背景」+「底色在父容器上」。把旧那一行注入回去时红（原文）：
  ```
  CameraCanvasViewTest > buildsWithoutTouchingTextureViewBackground FAILED
      java.lang.UnsupportedOperationException at CameraCanvasViewTest.kt:33
  1 test completed, 1 failed
  ```
  移除后绿。
- 教训（写进线程纪律）：**凡是改 `MainActivity` 的构建路径，先在 `.217` 上 `am start` 跑一次再交付**。
  源码级断言只说明「哪块画布存在」，一次构造都没跑过 —— 这次的崩溃正好落在这个缺口里。

## 改了什么

- `apps/android/app/src/main/java/com/nycdesk/app/MainActivity.kt`
  - 画布仍在通道卡里（`lanesCard.body.addView(buildCameraCanvas())`），但改成 `TextureView`；
    `applyCameraCanvas()` 是显隐与接流的唯一入口；`cameraWatchTick`（1s）负责首帧兜底与实测帧率。
  - `sess.onCameraFrame` → `cameraPlayback.submit(frame)`（不再看任何 `visibility`）。
  - 删除 `buildCameraPanel` / `applyCameraPanel` / `attachCameraDrag` / `placeCameraPanel` /
    `samePanelLayout` / `safeTopPx` / `cameraLabelText` / `onCameraToggled` / `applyControlCameraPreview`，
    以及 `cameraPanel`、`cameraSurface`、`cameraLabel`、`cameraAspect`、`cameraDock`、`controlCameraSurface` 六个字段。
- `apps/android/app/src/main/java/com/nycdesk/app/media/CameraPlayback.kt`（新）：帧只交给当前解码器 +
  `framesIn`/`framesDelivered` 计数（JVM 可驱动）。
- `apps/android/app/src/main/java/com/nycdesk/app/session/MediaSwitch.kt`：摄像头开关的副标题从
  「画面在右上角的小窗里，点小窗的 × 关闭」改成「画面在控制页「通道」卡下面 · N 帧/秒」。
- `apps/android/app/src/main/java/com/nycdesk/app/view/CameraProblemText.kt`：`NO_SURFACE_REASON` 的
  「小窗的 Surface」→「画布的 Surface」。
- 删除：`view/CameraDock.kt`、`view/CameraPreviewLayout.kt`、`view/CameraSurfaceChoice.kt` 与对应三个单测。
- 新增测试：`test/CameraCanvasWiringTest.kt`（4 条源码级断言）、`test/media/CameraPlaybackTest.kt`（4 条行为断言）。

## 红 → 绿

红（实现前，`./gradlew :app:testDebugUnitTest --rerun-tasks --tests com.nycdesk.app.CameraCanvasWiringTest`）：

```
CameraCanvasWiringTest > frameDispatchDoesNotConsultAnyPageVisibility FAILED
    java.lang.AssertionError at CameraCanvasWiringTest.kt:92
CameraCanvasWiringTest > controlPageCanvasIsTheOnlyCameraSurface FAILED
    java.lang.AssertionError at CameraCanvasWiringTest.kt:67
CameraCanvasWiringTest > floatingCameraWindowIsGoneWithItsGeometry FAILED
    java.lang.AssertionError at CameraCanvasWiringTest.kt:42
CameraCanvasWiringTest > decoderBindAndFrameDeliveryAreObservableInLogs FAILED
    java.lang.AssertionError at CameraCanvasWiringTest.kt:98
4 tests completed, 4 failed
BUILD FAILED in 3m 43s
```

绿：
- `CameraCanvasWiringTest` 4/4、`CameraPlaybackTest` 4/4（`--rerun-tasks`，BUILD SUCCESSFUL）。
- Android 全量单测：1550 用例、3 skip、0 失败（`--rerun-tasks`，6m 56s；同一棵树早前一轮出现过
  `PathRaceTest > 两条腿都不通时每条原因都在` 的时序假红，重跑即绿，与本次改动无关）。
- 门禁：见下。

## 门禁数字

（待补：全量门禁在最终树上重跑）

## 三问一行

- **必须吗**：必须。两块画布同时能接流，帧落到哪一块取决于页面可见性；而留下的那块即使拿到了帧也显示不出来（SurfaceView 图层）。
- **客户需要吗**：需要。用户点名「文件按钮下面那块是要用的」，并且要看见画面。
- **缺了达不到要求吗**：达不到。只删一块不换呈现方式，等于把一块永久黑框留给用户。

## 没做到 / 未验证

- **真机目视复验待做**：新 APK（release 签名，`dc88cafd60aecfbc…`，head `5a301fcf0` + 工作区改动）已
  装到 `.217`（10:14:49），需要用户连一次并点控制页「摄像头」，我这边读 logcat（`camera_decoder_bind` 的
  `canvas=` 与 `surface=` 相同、`inputFps>0`）并截一张（前台是我们的 App）作为证据。
- 桌面端未改动（只有一块画布），`flutter analyze` / `flutter test` 数字见门禁段。
- 每流 CSD/IDR 属 #47（NYCD-256），本轮未动。

## 桌面为什么没这个问题

桌面只有一块摄像头画布：`CameraWindow`（`camera_window.dart:188`）挂在会话页 `Stack` 最上层
（`session_shell_page.dart:1072`），画面来自原生共享纹理 `Texture(textureId:)`（`:320`）。`ControlPanel`
（`control_panel.dart`）里**零** camera 引用（`rg -i camera` 无命中），所以不存在「控制页文件区下面
还挂着一块」这件事，也没有第二块面抢帧。安卓这边出问题的两点（两块 Surface 抢一个解码器槽、
SurfaceView 在滚动卡片里）在桌面都不成立。
