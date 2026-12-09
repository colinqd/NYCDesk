# NYCD-191 Android 被控端 · 会话宿主（TLS + SRP + 前台服务）

## Outcome

Android 第一次能当**被控端**：手机监听用户端口，用 Keystore 里生成的自签证书跑 **TLS 1.3**，
用**配对码 + SRP-6a** 认证主控端，握手后按桌面宿主同一套线上格式下发媒体包、接收输入帧，
并由前台服务保活、通知栏提供「点按断开」。被控页从「本端暂不支持」变成可用：
端口、配对码、会话指纹（SPKI SHA-256）、允许/断开都在同一张卡上。

已落地（生产路径，非演示）：

- `net/host/` 契约：`FrameSource` / `InputSink` / `EncodedFrame`，签名与规格逐字一致。
- `HostSession`：真 `SSLServerSocket`（TLS 1.3 only）+ 真 SRP 服务端 + `Framing`/`MediaHeader`
  编解码；媒体按 1200 字节分片（协议常量），有界帧队列做背压；输入分发到 `InputSink`；
  摄像头/麦克风未授权时回 `Denied + CAMERA_DENIED/AUDIO_DENIED`。
- `HostService`：`mediaProjection|dataSync` 前台服务，`START_NOT_STICKY`，
  通知标题「NYCDesk 被控中 · 点按断开」，点通知 = `stopByUser()` + `stopSelf()`。
- `HostUiController`：`idle → consent → waiting → controlling → stopping → idle`，
  非法转移一律忽略（有单测）。
- `MainActivity` 被控页接线：端口/配对码/指纹/开始/断开；缺通知权限时给「打开通知设置」；
  MediaProjection 授权流程已接（等 192 的帧源声明 `needsUserConsent=true` 就会真正弹出）。
- `ConnectScreen.Capability.ANDROID.controlledDirect = true`；`controlledSignaling` 已改为 true
  （NYCD-193 的注册客户端已交付并接上）。

**本批之后已接上 192 的采集与 193 的注入/注册**，占位实现只在接线前使用：

- `MainActivity.onCreate`：`hostEngine.frames = AndroidHostFrames(applicationContext)`；
  `hostEngine.inputSink = AccessibilityInputSink()`。
- `HostSession` 的 `camera_list` / `audio_list` 的 `allowed` 改成「用户授权 **且** 本端做得到」；
  192 报 `camera=0`、音频只有 PCM 没有 AAC，所以两路都如实为 false，不报自己做不了的能力。
- 信令模式在会话进入 WAITING/CONTROLLING 后注册到选中的服务器（必须有 pin），断开、切回直连、
  页面销毁时 `stop()`；被控页显示注册中/已注册/重连/被拒的真实状态，拒绝原因是原样的
  `code + reason`。
- 无障碍服务未开时 `HostSession` 在分发前就拒绝输入并单独计数 `inputRejected`，一条都不进注入端；
  被控页显示「输入：无障碍服务未开启，去设置里打开 NYCDesk 输入」。
- 会话结束（对端 Bye / 断开 / 出错）自动回 IDLE：端口关闭、配对码作废、前台服务停止，
  页面写明「会话已结束…请重新点允许被控（会重新请求屏幕录制授权）」。
- 产品版本 `VERSION` 提到 **0.5.0**，Android 包 `versionCode 500`；Dart `kAppVersion`/pubspec 同步。

能力边界仍然如实：**摄像头未交付**、**麦克风只有 PCM 无 AAC**（本批被控端不出声）。
这两条不是占位，是 192 的交付范围，界面上有一行能力说明。

## PR

按 CREW 规则本批**不 push、不开 PR**。分支与 head sha 见文末。

## 合并后修掉的测试竞态（Captain 在 main 的 head 上复现）

**现象**：`HostSessionTest` 偶发 `ConcurrentModificationException`，堆栈落在
`HostTestSupport.kt:165 waitUntil`（测试线程正在 `any {}` 遍历记账列表）。

**根因（在测试夹具，不在产品代码）**：`RecordingInputSink` 的 `pointers/keys/wheels` 与
`HostSessionTest.echoes` 用的是 `Collections.synchronizedList`。这个包装只给**单个方法**加锁，
`iterator()` 返回的仍是原列表的迭代器；`any {}` 在测试线程遍历时，会话/echo 线程 append，
就会在迭代器里抛 CME。原线程没撞到只是因为窗口很窄：遍历发生在断言前的毫秒级，
而 append 只在客户端发帧/回包那一刻发生；CI 更忙时窗口变大。

**产品侧排查结论**：`net/host` 没有向外部暴露共享可变集合——
`HostFrameQueue` 的 `ArrayDeque` 只在锁内访问；`HostSession.Wire.pending` 只有读线程写；
`HostMedia` 的 `ArrayList` 是每次调用内部的局部量。唯一共享的记账容器都在测试里。

**修法**：夹具与用例的 `pointers/keys/wheels/echoes` 全部改成 `CopyOnWriteArrayList`
（快照迭代：遍历期间 append 不会 CME）。没有加 sleep、没有重试、没有 `@Ignore`。
提交 `ff46b4b9`。100 轮定向探针 0 次失败；随后两次全量 `--rerun-tasks` 均 0 失败。

## NYCD-192 接线（帧源 + 能力位）

- `MainActivity.kt`：`hostEngine.frames = AndroidHostFrames(applicationContext)`。
  用 `applicationContext` 是因为 `HostEngine` 是进程级单例，钉住 Activity 会漏一整个界面；
  `getMediaProjection` 在应用上下文下可用。
- `HostSession.Config` 新增 `cameraSupported` / `audioSupported`（默认 false），
  `camera_list.allowed = allowCamera && cameraSupported`、`audio_list.allowed = allowMicrophone && audioSupported`。
  `HostEngine.start(...)` 新增同名参数，`MainActivity` 传
  `AndroidFrameSource.CAMERA_SUPPORTED` / `AUDIO_SUPPORTED`（当前都是 false）。
- 被控页媒体卡新增一行：「摄像头本批未交付（capability.camera=0）；麦克风只到 PCM 采集，
  还没有 AAC 编码，本批不出声。」
- 测试：能力位 false 时 `allowed=false`（即使授权开着）、能力位 true 时 `allowed` 跟随授权
  （证明不是恒 false）；`NullFrameSource` 接上后会话保持、零帧、不崩。

## NYCD-193 接线（注入 + 信令注册）

- 清单新增 `.input.NycdeskAccessibilityService`（`BIND_ACCESSIBILITY_SERVICE` +
  `android.accessibilityservice.AccessibilityService` intent-filter +
  `@xml/accessibility_service_config`）；配置只申请 `canPerformGestures` /
  `canRetrieveWindowContent`，`flags=0`，**没有新权限**。
- `res/values/strings.xml` 新增服务名与说明两条；`res/xml/accessibility_service_config.xml` 新建。
- `MainActivity`：`hostEngine.inputSink = AccessibilityInputSink()`；`HostRegistration().attach { … }`；
  会话 `WAITING`/`CONTROLLING` 且模式为 SIGNALING 时
  `start(Request(serverBook.selectedServer()!!, code, listenPort, sessionPin = fingerprintHex))`，
  `IDLE`/`STOPPING`/切回直连/`onDestroy` 时 `stop()`；同一组 `(服务器, 端口, 配对码)` 不重复 start。
- 被控页 `controlledSignaling` 状态行改成真实状态：注册中、已注册（含配对码与地址）、
  重连中（含次数/退避/原因）、被拒（`code + reason`）；无 pin 的服务器与未选服务器在启动闸门处
  直接给出原因，按钮禁用。
- `ConnectScreen.Capability.ANDROID.controlledSignaling = true`，summary 同步。
- `HostSession`：`input.isReady()` 为 false 时在分发前拒绝并 `inputRejected++`，
  不把事件交给 sink 再指望它自己拒绝。
- 测试：无障碍未开 → 输入被拒、`sink.pointers` 为空、会话不崩；能力位 true 后
  `ConnectScreenTest` 的旧期望（「本端暂不支持」）更新为新事实。

## Needs

- 真机验证 **DEFERRED**（没有授权测试机，用户自己装 APK 点，三步见下）。未验的点：
  `AndroidHostFrames(applicationContext)` 拿 `MediaProjection`、`getMediaProjection` 在
  `mediaProjection` 前台服务之后调用（代码顺序满足，无真机日志）、无障碍服务的系统绑定、
  信令注册在真实服务器上的心跳/重连。
- `AndroidFrameSource` 的音频 `updateGrants` 没有接线；`AUDIO_SUPPORTED=false`，
  所以本批不会启动 PCM 采集，也不出声。等音频编码（AAC）交付时再补这一跳。
- 信令注册真连需要在手机上有一台带 pin 的服务器条目；没有时被控页会如实显示
  「这台服务器还没有 pin」，不会拿未认证的服务器注册。

## Cost

本线程未记录 token 成本；耗时约 2.5 小时（含基线复跑、53 条新用例与两轮门禁修正）。

## Lesson

1. **主控端 SRP 客户端不规范化配对码。** `SessionClient.srpHandshake(code)` 把字符串原样
   当 SRP 口令；服务端 `HostSrp` 会规范化。调用方必须先 `ConnectCode.normalize`（主控 UI 的
   生产路径确实这么做了）。跨端用例最初传 `"abcd 2345"` 就得到 `AUTH_FAILED`——这不是服务端
   的 bug，但接口两侧口径不对称，值得在下次改动时钉住。
2. **`camera_start`/`audio_start` 的 id 是可选键，不能用 id 判别消息。** 生成器对空串省略
   `camera_id`/`audio_id`，判别只能靠 `width/height/fps` 或 `kbps`；用 id 判别的表现是
   「未授权请求静默无回执」，主控端一直转圈。
3. **`session.text` 与 `session.input` 是两条独立序号线。** 合成一条去重会在用户开始打字时
   把第一批文本全判成过期（已单测钉住）。

## 接口最终签名

```kotlin
interface FrameSource {
    fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit)
    fun stop()
    fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int)
    fun needsUserConsent(): Boolean
}

data class EncodedFrame(
    val data: ByteArray,      // Annex-B H.264 码流（与桌面宿主同一格式）
    val keyframe: Boolean,
    val ptsUs: Long,
    val width: Int,
    val height: Int,
    val streamId: Int = 0,    // 0 = 屏幕；1 = 摄像头（沿用桌面口径）
)

interface InputSink {
    fun isReady(): Boolean
    fun notReadyReason(): String?
    fun onPointer(action: Int, x: Float, y: Float, button: Int, deltaX: Float, deltaY: Float)
    fun onKey(action: Int, keysym: Int, text: String?)
    fun onWheel(deltaX: Int, deltaY: Int)
    fun releaseAll()
}
```
来源：`net/host/FrameSource.kt:13`、`net/host/InputSink.kt:11`。

**实现方必须读的单位口径**（`net/host/HostInput.kt` 顶部有同一份）：
`onPointer` 的 `x/y` 是 **0..1 归一化**（协议 `x_norm/y_norm ÷ 10000`），`deltaX/deltaY` 是协议
`dx/dy`；`button` 0=None/1=Left/2=Right/3=Middle/4=X1/5=X2；`onKey` 的 `action` 用
`KEY_DOWN=0/KEY_UP=1/KEY_TEXT=2`，`keysym` 是 set-1 扫描码，文本注入 `keysym=0`、`text` 非空；
`onWheel(deltaX, deltaY)` = `(hwheel, wheel)`，符号沿用协议。`modifiers` 在固定签名里没有
承载字段，主控端把修饰键作为独立 Key 帧发来。

## 握手时序（谁发什么）

```mermaid
sequenceDiagram
    participant C as 主控端（桌面/手机）
    participant H as Android HostSession
    C->>H: TCP + TLS 1.3 握手（服务端只有自签证书，客户端 pin 或 SRP 认身份）
    C->>H: HELLO（裸 JSON：version/platform/device_id/capabilities + srp_client_A + srp_nonce）
    H->>C: AUTH_CHALLENGE（method=srp6a, salt(16B), iterations=0, nonce(8B), server_B(256B), group）
    C->>H: AUTH_RESPONSE（device_id, proof=M1, version, srp_nonce 回显）
    H->>C: START（role=Host, session_id, coord_space=absolute_norm, profile=Office,
                  displays=[{id:1,...}], proof_m2, cursor_baked=false）
    H->>C: camera_list（allowed=设置值, cameras=[]）
    H->>C: audio_list（allowed=设置值, devices=[]）
    H-->>C: 媒体包（20B 小端头 + Annex-B，1200B/片，frame_id 单调）
    C->>H: session.input / session.text
    C->>H: camera_start/stop、audio_start/stop（未授权 → camera_state/audio_state Denied+错误码）
    C->>H: session.bye
```

线上细节：所有控制消息是**裸 JSON**（无 `{id,body}` 信封），外层是 `[u32 LE 长度][载荷]`
（`net/Framing.kt`）；媒体头 20 字节小端，与 `native/common/src/media/video_wire.cpp` 同字段。
配对码在服务端先规范化（去空格/连字符、转大写），A/M1/M2 复用 `crypto/Srp6a` 的公开公式，
服务端只补 `B/S`（`HostSrp`）。

## 开启/断开的生命周期

- `HostSession.start()` **同步绑定**端口：返回即监听，失败直接抛
  `HostSessionException("端口 x 已被占用…")`，不留半成品。
- 一次只服务一条连接（accept 循环在会话结束前不接受下一条），避免两个主控端同时注入。
- `HostSession.stop()` 关监听、关当前连接、`FrameSource.stop()`、`InputSink.releaseAll()`，
  并 join accept 线程；测试在小 socket 上断言端口不可达。
- 断开即失效：被控页在 `stopping → idle` 时**换一个新配对码**（旧码不再可用）。
- 授权（配对码、MediaProjection 结果）只在本进程内存里，不落盘；服务 `START_NOT_STICKY`。

## 权限与前台服务

- 清单新增：`FOREGROUND_SERVICE_MEDIA_PROJECTION`、`FOREGROUND_SERVICE_DATA_SYNC`；
  服务 `.net.host.HostService`，`foregroundServiceType="mediaProjection|dataSync"`、
  `stopWithTask="true"`（用户划掉 App = 结束被控）。
- 通知权限（API 33+）：启动时不阻塞流程；被拒时被控页显示原因并提供「打开通知设置」。
- MediaProjection：`FrameSource.needsUserConsent()` 为 true 时先弹系统授权，拒绝则状态机
  回到 `idle` 并写明「没有屏幕录制授权」，不启动服务。192 的 `AndroidHostFrames` 恒为 true，
  所以现在每次开会话都会请求一次屏幕录制。
- 无障碍服务（193）：`.input.NycdeskAccessibilityService` 声明 `BIND_ACCESSIBILITY_SERVICE`
  （系统持有，不是新权限）、`canPerformGestures` + `canRetrieveWindowContent`、`flags=0`；
  未在系统设置里打开时注入侧每次读活值，全部拒绝并给出可显示的原因。

## 测试与证据

`./gradlew :app:testDebugUnitTest --rerun-tasks`（最终 head `58b6f826`，连跑两次）：
**1329 / 0 / 3**，两次退出码都是 0（日志 `~/.capy/work/nycd191/last-{1,2}.log`，`FAILED` 计数 0）。
`1222` 是合并 192 后的数；并入 193 与新增用例后为 1328，再加「会话结束回 IDLE」一条为 1329。

新增用例覆盖：

- `HostSessionTest`（14）：真 TLS 1.3 协商、客户端 `verifiedPin ==` 被控端指纹、真 SRP 成功、
  配对码错误 `AUTH_FAILED` 且监听继续、无配对码构造即拒绝、帧逐字节下发、输入落到假注入端
  （坐标/按钮/按键/滚轮/releaseAll）、摄像头/麦克风未授权回 Denied、采集端报错保留原因、
  断开后端口不可达且 releaseAll/停帧源、降规格转发、nonce 重放窗口；
  **新增**：能力位 false 时列表 `allowed=false`（授权开着也不许报 true）、能力位 true 时跟随授权、
  `NullFrameSource` 零帧不崩、输入后端不可用时输入被拒且 `sink.pointers` 为空。
- `HostSrpTest`（7）：与生产客户端 `crypto/Srp6a` 跨端互验、M2 一致、错码/篡改 M1/越界 A 拒绝、
  挑战不可复用、规范化向量。
- `HostCertificateTest`（7）：EC/RSA 自签证书可解析、`verify(leaf.publicKey)` 通过、
  **改一个签名字节必须验不过**（NYCD-124 的反例要求）、指纹 = SPKI SHA-256、私钥与证书配对。
- `HostUiControllerTest`（9）：完整状态流转、非法转移被忽略、授权后从 CONSENT 启动、
  启动闸门三段文案、被拒连接不停监听、通知文案、配对码生成/展示。
- `HostInputTest`（10）、`HostMediaTest`（5）、`HostFrameQueueTest`（5）：判别/去重/单位、
  20B 头与 1200B 分片可被 `MediaHeader` 读回、背压丢非关键帧但保关键帧。

真 TLS 证据是**客户端对象**读出来的，不是服务端参数自证：
`assertEquals("TLSv1.3", client.negotiatedProtocol)`、`assertEquals(host.fingerprint, client.verifiedPin)`。

门禁：Captain 明确这批只交 Android 单测、不用重跑，所以**本批未重跑**门禁。
上一批在 `cc761abc` 上实测 `runall.py` 10/10、`--selftest` 44/44、`gen.py --check`
`12 file(s) up to date (schema_rev=25, messages=55, errors=34)`；本批只改 Android 源码/资源/测试，
未动协议生成物。

## 模拟机实测（2026-12-09，AVD `nycdesk-test` android-34 / emulator-5556）

本轮是 Captain 在模拟机上真跑后交回的缺陷；修复后在同一台模拟机上验到端到端。

### A. TLS 握手：Keystore 摘要不兼容（阻塞级）

**根因**：`AndroidHostIdentityStore.generate` 只允许 `DIGEST_SHA256`。TLS 1.3 的
CertificateVerify 由 Conscrypt 走**裸 ECDSA**（`NONEwithECDSA`），Keystore 直接抛
`KeyStoreException: Incompatible digest (INCOMPATIBLE_DIGEST)`，握手在建连处断。
**修法**：key 改为 `setDigests(DIGEST_NONE, DIGEST_SHA256)`；旧 key 的探针增加一次
`NONEwithECDSA` 签名，签不过就删掉重生成（否则重装后仍复用坏 key）。
`crypto/DeviceIdentity.kt` 同一写法一并改（当前只做展示/deviceId，但将来做客户端证书会撞同一堵墙）。

**模拟机证据（原始输出）**：

```
session_tls=1.3 role=client peer=127.0.0.1:17812 peer_pin=19f79da7d7aeaea060e0387e2104787cc033963ceaa288c51d7a3f9f6f0a57e1
srp_ok method=srp6a group=rfc5054-2048 role=client
video_rx frames=30 bytes=1060698 fps=17.7 keyframes=1 dropped=0 ... reconnects=0 frame_gap_p50_ms=46 frame_gap_p95_ms=91
```

BMP：`C:/Users/DHL/.capy/work/nycd191/video.bmp`，886x1920，6,804,534 字节；
逐像素检查 1,701,120 个像素**全部非黑**（`sum(rgb)>24`），808 种颜色，中心像素 `(239,239,243)`。
不是黑帧、不是占位图。

同轮还修掉两个 JVM 单测照不到、模拟机必现的问题：

1. `AndroidHostFrames.create()` 在调用时立刻 `getMediaProjection`，而 `HostService.start()`
   只是发出请求、`startForeground` 在另一条线程上；取早了就是 null。改成惰性供应函数，
   等 `FrameSource.start()`（会话建立后）再取。
2. `VideoFormatSpec` 传了 `KEY_PREPEND_HEADER_TO_SYNC_FRAMES`，模拟机的
   `c2.android.avc.encoder` 在 `configure` 阶段判 `BAD_VALUE`（logcat：
   `Failed to set KEY_PREPEND_HEADER_TO_SYNC_FRAMES` / `configure failed err 0xffffffea`），
   采集整条起不来。该键只是提示，参数集本来由 `AnnexB.ensureParameterSets` 补齐，已删除；
   用例改成断言「不再传这个提示」。

**会话结束（Captain 2026-12-09 拍板）**：一张 MediaProjection 授权只能服务一条会话，
所以会话结束（对端 Bye / 断开 / 采集出错）后**自动回 IDLE**：端口关闭、配对码作废、
前台服务停止，页面详情写「会话已结束：<原因>。要再次被控请重新点「允许被控」
（会重新请求屏幕录制授权）」。不再停在「等待连接」——端口还开着但下一次连接必被系统拒绝，
那是骗人的状态。用户再点「允许被控」会重新走 `beginConsent` → 系统屏幕录制授权。

这条路径还逼出一个旧崩溃：`renderControlled` 在 IDLE 切换时先 `setText(新配对码)`、之后才
记 `renderedHostState`，`afterTextChanged` 重入时条件仍成立，递归到 `StackOverflowError`
（logcat 有栈，PID 7195）。改成先落账状态再改控件后不再重入；模拟机完整链路复验通过。

### B. 被控状态没进顶栏/标题徽标/底部状态栏

**根因**：`hostEngine.onChanged` 只调 `renderControlled()`（页面正文），而顶栏徽标、
`controlledBadge`、底部 `statusText/statusLeft` 都在 `renderStatus()` 里，且只认主控会话的
`lifecycle.phase`。所以状态机到了 WAITING，这三处仍显示「未开启」。

**修法**：`renderStatus()` 在 `currentPage == CONTROLLED` 时直接取 `hostBadgeState()`
（WAITING→等待连接 / CONTROLLING→被控中 / STOPPING→正在断开 / CONSENT→等授权 / IDLE→未开启），
四处用同一个 `(label, tone)`；`onChanged` 同时刷新 `renderControlled()` 与 `renderStatus()`。

**前后对比（同一页的 uiautomator 文本，按出现顺序）**：

```
断开时 before.xml： 11 未开启 | 19 未开启 | 63 未开启 | 64 被控：未开启
等待时 after.xml ： 11 等待连接 | 19 等待连接 | 63 等待连接 | 64 被控：等待连接
```

（11 = 顶栏右侧徽标；19 = 「被控端」标题右侧徽标；63 = 底部左侧；64 = 底部中间。）

### 自动回 IDLE 的模拟机复验（0.5.0 release）

客户端 `--frames 30` 收满后发 Bye；被控端自动停端口/服务并回 IDLE，App 全程在前台：

```
video_rx frames=30 bytes=1330388 fps=18.6 keyframes=1 ... reconnects=0
```

页面文本（uiautomator，`ended3top.xml`）：

```
 4 未开启        ← 顶栏右侧徽标
 6 未开启        ← 「被控端」标题右侧徽标
 7 状态：会话已结束：对端断开了会话。要再次被控请重新点「允许被控」（会重新请求屏幕录制授权）。
30 未开启        ← 底部状态栏左侧
31 被控：未开启  ← 底部状态栏中间
32 0.5.0
```

端口已关（HostSession.stop），配对码换成新的（`D7HFSG3S`），没有再停在「等待连接」。

## 版本号 0.5.0 / 500（COL-219）

产品版本唯一真源是仓库根 `VERSION`，`apps/android/app/build.gradle.kts` 从它算
`versionName`/`versionCode`（`major*10000 + minor*100 + patch`）。把 `VERSION` 改为 `0.5.0`
后 Android 包实测 `versionName=0.5.0 / versionCode=500`。Dart 侧同步：
`apps/desktop_ui/lib/src/shell/app_info.dart` 的 `kAppVersion`、`pubspec.yaml` 的
`0.5.0+500`、`app_shell_test.dart` 的状态栏断言。`theme_tokens_test` 本来就断言
「pubspec == VERSION == kAppVersion」，这次一起过。

Release 包（`assemblesRelease`，`NYCDESK_KEYSTORE_PROPERTIES=D:/CapyData/keys/keystore.properties`）
实测 `versionCode=500 versionName=0.5.0`。

## 真机三步验法（用户自己点，DEFERRED）

1. 装 APK（路径与 sha256 见文末）→ 系统设置里打开「NYCDesk 输入」无障碍服务 → 首页「被控端」。
   先试**直连**：记下端口/配对码/指纹，点「允许被控」；会先弹屏幕录制授权，同意后状态为
   「等待连接 · 端口 7812」，通知栏出现「NYCDesk 被控中 · 点按断开」。
2. 桌面主控端直连填手机 IP:端口 + 配对码。预期：TLS + SRP 完成、状态「被控中」、**有画面**；
   用主控端点/滑/打字，手机应真的响应（无障碍没开时被控页会显示原因、主控端操作不落地）。
   再试**信令**：选一台带 pin 的服务器，切到「信令服务器」→ 允许被控；被控页应显示
   「已注册：host:port」+ 配对码 + 地址；主控端按配对码 lookup 连接。
3. 下拉通知栏点「NYCDesk 被控中 · 点按断开」→ 回到「未开启」、注册状态「已停止」，
   通知消失；再从桌面连同一端口应失败。配对码已换新，旧码不再可用。

日志：`adb logcat -s nycdesk NycDeskMain`（不出现配对码/pin/画面内容）。

## 未验证 / 明确不做的

- **真机 DEFERRED**：Keystore 生成的 EC 私钥走 TLS 1.3 服务端、Conscrypt 对自签证书的接受、
  Android 14 的 `startForeground(mediaProjection)`、MIUI 前台保活——都未在手机上点过。
- 真机上的画面/注入/注册未验：`AndroidHostFrames(applicationContext)` 与
  `getMediaProjection` 的调用时序、无障碍服务由系统绑定后的 `dispatchGesture`、
  注册在真实服务器上的心跳与重连，都没有手机日志。
- 摄像头未交付（`capability.camera=0`）；麦克风只到 PCM，没有 AAC 编码，`AUDIO_SUPPORTED=false`，
  本批被控端不出声。`AndroidFrameSource.updateGrants` 未接，音频授权开关打开也不会启动 PCM 采集。
- 没有实现 `session.stats`/`video_feedback` 的自适应消费（本批只做输入/媒体/授权/断开子集）；
  未知消息只回一条非致命 `VERSION_UNSUPPORTED`，不发明新消息。
- 入站连接历史仍是空表（本版不落盘记录，避免把配对码/地址写进历史）。

## 三问（增删内容前）

三问：必须=是；客户需要=是；缺了达不到要求=是（被控端是用户 2026-12-08 明确要开的功能；
TLS/SRP/前台服务/断开入口都是它的硬前提）。

## 192 / 193 的实际接线（本批已落地）

```kotlin
// MainActivity.onCreate
hostEngine.frames = AndroidHostFrames(applicationContext)
hostEngine.inputSink = AccessibilityInputSink()
hostRegistration.attach { state -> runOnUiThread { hostRegistrationState = state; renderControlled() } }
// 会话进入 WAITING/CONTROLLING 且在 SIGNALING 模式：
hostRegistration.start(
    HostRegistration.Request(
        server = serverBook.selectedServer()!!,
        pairCode = snapshot.activePairCode!!,
        listenPort = snapshot.listeningPort!!,
        sessionPin = snapshot.fingerprintHex,
        capabilities = listOf("input", "video"),
    ),
)
// 断开/切回直连/onDestroy：hostRegistration.stop()
```

## 分支 + head sha + 测试数字

- 分支：`feat/android-host-session`
- head：`58b6f826`（会话结束回 IDLE + 0.5.0；其前 `e9c01ad4` 报告、`410c6128` 模拟机修复、
  `714b40d9` 报告、`b39cba80` 接 193、`8c3617d6` 合并 193、`0ec08a0b` 接 192、
  `ffec5477` 合并 main、`ff46b4b9` 竞态修复）
- Android 单测（同一 head，连跑两次）：**1329 / 0 / 3**、**1329 / 0 / 3**，两次 `exit=0`
  （`~/.capy/work/nycd191/last-{1,2}.log`）
- **Release APK**（本 head，`assembleRelease` + `NYCDESK_KEYSTORE_PROPERTIES`）：
  `C:/Users/DHL/.capy/work/nycd191/nycdesk-0.5.0-release.apk`
  sha256 `53359e7905736a390e9b91758e011de7a6ddf388ca90ee4288af4c3153696b5f`
  （前 16 位 `53359e7905736a39`），**1,342,476 字节**，`versionName 0.5.0 / versionCode 500`。
  重建：`git checkout feat/android-host-session` 后
  `NYCDESK_KEYSTORE_PROPERTIES=D:/CapyData/keys/keystore.properties ./gradlew :app:assembleRelease`。
- 门禁：10/10；selftest 44/44；`gen.py --check` 12 文件 up to date
- 合并：`a4486703`（main 956f5cab；日志页/日志盒一律保留 main 版本）
