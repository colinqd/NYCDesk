# NYCD-151 缩放/拖动花屏 + 主控端断开后壳仍显示「有会话」

- 分支：`fix/NYCD-151-artifacts-session-release`（本地提交，未 push、未开 PR）
- 真机验收：**DEFERRED**（三步验法见 §7）
- 现场：2026-12-05 14:18，Android 主控经中继连 Windows，GDI 捕获下画面正常

## 1. 结论

两个缺陷都**不是**"表面没刷新"，各自有一条可以在代码里指到的因果：

| # | 现象 | 根因 | 位置 |
|---|---|---|---|
| 1a | 缩放/拖动就出现重复叠影与错位条带 | `SurfaceView` 没有 `setFixedSize`，**缓冲几何跟随图层矩形**；而图层矩形每次缩放/拖动都在变 → `MediaCodec` 往一块形状已经变了的缓冲里写 | `MainActivity.applyVideoGeometry` / `pinSurfaceBuffer` |
| 1b | 读数 `ack桌面 572×1080 ≠ 618` | 宿主用**交付帧尺寸**当 `ack.source_*`；GPU 交付路径下交付的已经是裁剪后那一块，于是 `crop/source` 恒等于整帧 | `host_runner.cpp` ack 组装处 |
| 2 | 主控端断开后被控端仍显示「有会话」 | `ControlledHostSignal.sessionDone` 是**死字段**：解析了、没人消费；`--serve` 长驻宿主不退出，界面于是永远停在 `controlling` | `controlled_session_controller.dart:_onStdout` |

## 2. 缺陷 1a：花屏是缓冲几何被图层拖着走

现场读数原文：

```
画面 618×1080 · 缩放 0.8x · 已偏移 · 整帧 572×1080 → 572×1080 (Normal) · 绘 947×1655 等比 四周黑边 · ack桌面 572×1080 ≠ 618
收帧 460 · drop 超时=316
```

三处排除了"渲染层只画变化区域"这一支：

1. 这条链路上**没有任何脏区重绘**：远端画面是 `SurfaceView`（SurfaceFlinger 合成的独立图层），
   每帧由 `MediaCodec` 整帧写进缓冲；本地 `InputPadView` 只画一个准星与诊断框（`InputPadView.onDraw`），
   不参与画面。所以"只画变化区域"在这个 App 里不存在。
2. `绘 947×1655` 比视口 `618×1080` 大 —— 这是**放大之后**的图层矩形（合并成一条读数时两个数取自
   同一时刻的同一份几何，见 `renderSummary`）。它本身就是**允许的**：放大到 2.1x 时图层必须溢出、
   由父容器裁掉。但它说明了一件事：**图层矩形每次缩放/拖动都在变**（`applyVideoGeometry` 每拍按
   `fit` 重设 `LayoutParams`）。
3. `SurfaceView` 没调 `setFixedSize` 时，缓冲几何**跟随视图尺寸**（`Surface.setDefaultBufferSize`
   在每次 layout 变化时被重设）。`MediaCodec` 的输出缓冲是在 `configure` 时按固定格式分配的，
   它不会被告知"你写的那块内存换了几何" —— 于是继续按旧 stride/尺寸写进新几何的缓冲，
   读出来就是**同一段内容在不同位置反复出现** + 条带。这正是"只在该伸缩时才出现"的形状。

修法（`apps/android/.../MainActivity.kt`）：

- 新增 `pinSurfaceBuffer()`：`holder.setFixedSize(帧宽, 帧高)`，把缓冲钉在**解码器自己报的帧像素**上；
- `onRemoteVideoSize` 变化时重钉（那一刻解码器自己也知道格式变了）；
- `surfaceChanged` 从空实现改成重新钉（Surface 重建后不继承旧的 `setFixedSize`）；
- 形状口径仍是 `VideoGeometry`：`surfaceBufferSize(帧宽, 帧高, 视口宽, 视口高)` 纯函数，
  帧尺寸未知时退回跟随视图（`setSizeFromLayout()`），不猜。

## 3. 缺陷 1b：`ack.source_*` 报的是"这一块"不是"桌面"

`host_runner.cpp` 改前：`ack.source_width = frame_width`，而 `frame_width = width`（本拍交付尺寸）。
在 `capture_delivered`（GPU 后端已在采集侧做完裁剪+缩放）分支里，`width` 就是裁剪后的输出，
于是 `ack.source == ack.crop == ack.out` —— 主控端按 `crop/source` 算出的归一矩形恒为**整帧**，
把这一块当成整块桌面铺满渲染区：画面比例与落点一起偏，而 ack 自身完全自洽。

改法：`media::AckSourceExtent(交付宽, 交付高, capture_source_w, capture_source_h)` 纯函数，
有采集源实测尺寸就用它，还没有（首帧之前）才退回交付尺寸。

**先红后绿（行为红，不是编译红）**：把 `host_runner.cpp` 的那一处还原成改前版本，重编
`viewport_ack_truth_tests`，用新夹具 `tests/support/delivering_capture_backend.hpp`
（GPU 交付型后端：桌面 640×360，交付 320×180）跑新用例，得到：

```
FAIL viewport_ack_truth_test.cpp:602 CHECK_EQ 失败: static_cast<int>(ack.source_width) == static_cast<int>(kSourceWidth)，实际 320，期望 640
FAIL viewport_ack_truth_test.cpp:603 CHECK_EQ 失败: static_cast<int>(ack.source_height) == static_cast<int>(kSourceHeight)，实际 180，期望 360
FAIL viewport_ack_truth_test.cpp:604 CHECK 失败: ack.crop_w < ack.source_width
FAIL viewport_ack_truth_test.cpp:605 CHECK 失败: ack.crop_h < ack.source_height
[  FAILED  ] viewport_ack_truth_declares_desktop_not_delivered_frame（4 处断言失败）
用例 3 个，失败 1 个，断言失败 4 处
```

`实际 320，期望 640` 与现场 `整帧 572×1080 → 572×1080` 是同一个形状。改回修复版后该用例通过。

## 4. 缺陷 2：`session.done` 被解析了，但没人消费

`parseControlledHostLine` 认 `session.done` 的 JSON 事件行（`controlled_host.dart:169`），
`ControlledHostSignal.sessionDone` 也带着它，但 `_onStdout` 只处理 port / linkState / spkiPin /
inputStats / fps / kbps / peerName / srpOk —— **`sessionDone` 没有分支**（`grep sessionDone`
在 `lib/` 里只有那三处定义）。改前的假设写在文件头：「一条授权只服务一条会话（host_runner 跑完一条就退出）」。
`--serve` 长驻之后这条假设不成立了：宿主跑完一场继续等下一场，`_onExit` 永远等不到，
界面就停在 `controlling`（「有会话」+「断开被控」）。

**先红后绿**（新增用例 `长驻宿主：会话正常结束（session.done）回到「在线」，新会话立刻能接上`，
断言在 `session.done` **之后、进程退出之前**读状态）：

```
Expected: ControlledPhase:<ControlledPhase.waiting>
  Actual: ControlledPhase:<ControlledPhase.controlling>
宿主还在等下一场会话，界面必须回到「在线」，不能停在「有会话」
package:flutter_test/src/widget_tester.dart 474:18  expect
test\controlled_session_controller_test.dart 270:7  main.<fn>.<fn>
```

改法：`session.done` 清掉**这一场**的量（`appliedInputs` / `controllingSince` / `sessionPin` /
`fps` / `kbps` / `peerName`），进程还在就回 `waiting`；配对码与端口是授权的，留着——
新会话不需要重新点「允许被控」。进程真的退出时仍由 `_onExit` 收尾（行为不变）。

## 5. 单测钉住的纯函数

`VideoGeometryTest`（16 → 19 条）：

| 断言 | 钉住的是什么 |
|---|---|
| `缩放与拖动只改图层矩形，解码器写的那块缓冲一直是帧像素` | 0.8x / 1.0x / 2.1x 下 `fit` 的矩形逐档变化，而 `surfaceBufferSize` 恒为 572×1080；并反向断言"图层确实变了"，防止被"什么都没变"满足 |
| `frameRect 幂等：已经按帧摆好的矩形再钳一次一分不动` | 出口钳制是幂等的（每帧重摆不漂） |
| `拖动只平移不改尺寸，重复读同一份几何不累积` | 2.1x 下拖 100px：宽高不变、left 恰好 −100；同一份几何连读两次逐位相同 |
| （既有）`任何倍率与面板尺寸下，生产链路的渲染矩形都不变形` | 绘制实心等比 |

`viewport_crop_test` 新增 `viewport_crop_ack_source_is_desktop_not_delivered_crop`：
桌面上报、首帧前退回、半残源尺寸退回三种输入。

`viewport_ack_truth_test` 新增 `viewport_ack_truth_declares_desktop_not_delivered_frame`：
真跑 `RunHost` + 真 SRP + GPU 交付型后端，断言 `ack.source_*` 是桌面、`crop < source`、
编码器输入 == `out_*`（四件事缺一不可：只有 `crop < source` 会被"没裁"满足，
只有 `source == 640` 会被"没跑"满足）。

## 6. 验证

| 项 | 命令 | 结果 |
|---|---|---|
| Android | `./gradlew :app:testDebugUnitTest --rerun-tasks` | 802 条，0 失败，0 错误，2 跳过（`VideoGeometryTest` 16→19） |
| Dart | `flutter test -j 1 test/controlled_session_controller_test.dart` | 30 通过 |
| Dart 全量 | `flutter test -j 1` | 629 通过 / 2 跳过 |
| 分析 | `flutter analyze` | No issues found |
| MinGW | `cmake --preset common-mingw-debug` + `--build` + `ctest` | 77/77 通过（含 `viewport_ack_truth` 3/3、`viewport_crop` 12/12） |
| MSVC | `bash tools/build/build_win_media.sh` + `ctest --test-dir build/win_media` | 零告警；31/31 通过 |
| 协议 | `python protocol/codegen/gen.py --check` | `12 file(s) up to date (schema_rev=23, messages=51, errors=31)` |
| 门禁 | `python tools/ci/runall.py` | 10/10 PASS（dup 17058/17384，headroom **+326**，`input_digest=ea1d06218611`） |
| 门禁自检 | `python tools/ci/runall.py --selftest` | **44/44 DETECTED -> OK** |

构建期撞到过 `cc1plus.exe: out of memory allocating 65536 bytes`：本机 commit 已用
36.8 GB / 上限 38.4 GB（`Get-Counter '\Memory\Committed Bytes'`），不是代码问题；
降到 `CMAKE_BUILD_PARALLEL_LEVEL=1` 后编过。

## 6.2 追加：桌面端连不上（第三件，现场 14:46）

**根因（代码可指）**：桌面壳作为主控端**只走直连** —— `FfiPairingGateway._startTls` →
`native.connectTls` → `nycdesk_connect_tls` → `StartClientSession`，拨的是
`config.endpoint.host:port`；FFI 里**没有任何信令 lookup 入口**（`lookup` 只出现在被控端的
自检 `signaling_probe.dart`，那是 shell 出去跑 `nycdesk_client.exe --via-signaling`）。
而 `pairing_page._loadServerBook()` 在服务器簿为空时把**端点层地址**当成对端播种进簿并直拨 ——
`docs/endpoint-config.md` 的标题与 §1 写明端点是**信令地址**（host/port/pins 绑的是信令服务器）。
于是桌面端拨 `signal.aisvr.asia:8443`：TCP 与 TLS 都通（那本来就是一台 TLS 服务），会话协议永远
没有回应 → 12s 后只剩一句笼统超时，服务端看不到 lookup、宿主看不到 `session.start` ——
与现场三条证据逐条吻合。

- 「引擎注册 PARTIAL」是**远端画面纹理**的引擎注册状态（`texture_registrar.dart`、
  `session_shell_page.dart:1763`），与 connect 无关，不参与任何判定：它不是这次连不上的原因。
- 先红后绿：改前该用例红 `Expected: empty / Actual: [Instance of 'ServerEntry']`（端点地址确实
  被播种成对端）；改为「簿为空就不猜」，界面写明「信令地址 … 不是被控端的直连地址」。
- 超时日志按段区分（`_stallPhase()`）：
  `TLS 未完成或对端不是 NYCDesk 主机（没有拿到对端证书）` vs
  `TLS 已通（对端出示 xxxxxx…）、会话握手没有回应`。

**未做（属新增能力，需要拍板）**：桌面壳的「按配对码 lookup → 拿候选 → 中继」这条路不存在。
跨网 / 中继场景下**即使地址填对也连不上**，要让 `lookup` 出现在服务端日志必须新增 FFI 入口与
信令流程——这是扩能力不是修 bug，本批未动。

## 6.3 追加：读数 `绘` 与 `整帧` 对不上（第四件上半）

现场第二条读数 `画面 878×1080 · 缩放 0.8x · 整帧 1216×824 → 1216×824 · 绘 930×1144 等比 四周黑边`
看起来自相矛盾，但 `画面 W×H` 打的是**解码帧**（`remoteVideoSize`），不是视口：930/1144 = 0.8130
= 878/1080，**等比成立**；视口是另一组数（0.8x 下 930×1144 = contain×0.8，且小于视口 →
"四周黑边"自洽）。真正对不上的是 `整帧 1216×824` 与帧 878×1080 —— 又是 §3 的 ack 谎报。

为了让下一条现场读数**不再需要推理**，`geometry=` 日志被拆成四个可分别断言的值并同打一行：

```
geometry=…|frame=878x1080|view=1163x1430|draw=930x1144@116,143|surface=930x1144@116,143|buf=878x1080|pan=…
```

`frame` = 形状事实，`view` = contain 的盒子，`draw` = 算出来的矩形，`surface` = 真正落到
SurfaceView 上的尺寸与 margin，`buf` = 钉给解码器的缓冲（`跟随视图` = 还没有帧）。

## 6.4 追加：「被控端提示占用」（第四件下半）

- 界面上的「有会话」只由 `ControlledPhase.controlling` 产生，而改前它**永不退出**（§4）——
  所以「主控端已断开、面板还写着有会话、还持续计时 00:31」就是同一个缺陷，本次已修。
- 「被占用」这句文案来自宿主 `exit 3`（单实例锁被占）→ `_onExit` → `_adoptAfterHeld` →
  判不成就 `conflict` 相（「被控端被占用」+「停止并重新启动被控端」按钮）。宿主 `--serve`
  串行接会话，`serve_session_end` 之后立即回到等会话（`native/host/main.cpp:1755-1778`），
  它自己**不会**把下一场拒成"占用"；占用只可能来自**两个宿主进程**（例如上一次的宿主还活着、
  App 又起了一个）。本次没有真机日志能证明是哪一个，未盲改，留 §7 验 2 第 4 步一起判。


## 7. 真机 DEFERRED：三步验法

**验 1a（花屏 + 显示不全）**——同一条会话里按 0.8x / 1.0x / 2.1x 各拖一次：

1. 连上桌面，点底栏「画面」把倍率调到 **0.8x**，单指按住画面横向拖一整屏再松手；
   看画面是否出现同一段文字在两处（叠影）或条带。**判据：不得出现**；读数应显示
   `画面 W×H · 缩放 0.8x` 且 `绘` 后面的尺寸小于视口。
2. 双击回 1.0x（读数 `缩放 1.0x`），同样横向拖一整屏、再纵向拖一整屏。**判据：不得出现叠影。**
3. 双击放大到 2.1x（读数 `缩放 2.1x`），横向、纵向各拖一次到边界。**判据：画面跟手、
   到达边界后不再移动、全程无叠影/条带**；`logcat -s NYCDESK` 里 `geometry=` 行的
   `pan=` 应在拖动中单调变化。
4. 三档都要看 `geometry=` 那一行：`buf=` 必须**始终等于** `frame=`（帧像素），
   `draw=` 的宽高必须与 `frame=` 同比例；`surface=` 与 `draw=` 应逐值相同（差 1px 是取整）。
   若 `buf` 跟着 `draw` 变，说明缓冲又在跟随图层 —— 那就是花屏的机制回来了。

**验 1b（ack 桌面宽）**：

1. 连接后把倍率调到 2.1x 并平移，让被控端产生裁剪帧。
2. 读屏上那行读数：末尾**不得**再出现 `ack桌面 … ≠ …`。
3. `logcat` 里 `viewport_ack crop=…` 与读数里的 `整帧` / `裁剪` 应一致；再点一次屏幕
   确认落点对准（点击目标处的人眼判定）。

**验 2（断开后壳的状态）**：

1. 被控端桌面 App 点「允许被控」，主控端连上，界面显示「当前状态：有会话」。
2. 主控端**主动断开**（或直接把主控端 App 杀掉）。
3. 判据：**500ms 内**被控端界面回到「当前状态：在线」（`controlled_session_controller_test`
   同一条路径）；宿主日志里应看到 `session.done` + `serve_session_end index=1 status=Ok`，
   进程仍在（`tasklist | findstr nycdesk_host`）。
4. 立刻用同一配对码重连：新会话直接建立（不需要再点「允许被控」），界面回到「有会话」。
5. 若第 4 步被拒，界面文案必须说清是"另一个宿主进程占着锁"还是"这次会话本身被拒"，
   同时 `tasklist | findstr nycdesk_host` 应当**只有一个** PID。

## 8. 没做到的

- 真机全部 DEFERRED（默认不碰任何手机，见 CREW §真机）。
- 1a 的**机制**证据在代码与 Android 平台行为一侧（缓冲几何跟随视图），设备上的
  最终确认必须靠 §7 验 1a；如果不钉缓冲仍会花屏，下一步是把缩放/平移改成图层 transform
  （`scaleX/translationX`），本次未做——那是一次更大的渲染层改动，没有真机不该盲改。

## 9. 与既有文档的关系

- `reports/NYCD-149.md` §2 的「ack 的 source_* 与 out_* 逐值相同」在这里被**修掉**（149 只改了
  主控端的形状来源，host 侧那条 `TODO` 留在 §7 的 Needs 里）。
- `reports/NYCD-145.md`（双路武装、宿主长驻）：本次缺陷 2 正是它的直接后果 —— 宿主不再退出，
  壳必须自己看 `session.done`。
