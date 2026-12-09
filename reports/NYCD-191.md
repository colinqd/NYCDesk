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
- `ConnectScreen.Capability.ANDROID.controlledDirect = true`；`controlledSignaling` 仍为 false
  （信令被控属 NYCD-193）。

**这一版没有画面与注入**：`NullFrameSource` / `UnavailableInputSink` 是显式占位，
页面上会写「输入：输入注入尚未就绪」。这不是静默降级——会话其余部分（TLS/SRP/端口/通知/
断开/媒体包格式）都是真的，且已被跨端用例逐条验过。

## PR

按 CREW 规则本批**不 push、不开 PR**。分支与 head sha 见文末。

## Needs

- NYCD-192：把 `MediaProjection` 结果交给自己的采集实现，并在 `MainActivity` 接线处把
  `HostEngine.frames` 换成 `HostFrames`（`needsUserConsent()=true`、`create(projection)` 返回
  `AndroidFrameSource`）。接口零改动。
- NYCD-193：把 `HostEngine.inputSink` 换成 `AccessibilityInputSink`；被控端信令注册交回后，
  再由 191 或 193 把 `controlledSignaling` 改成 true（本批按任务书保持 false）。
- 真机验证按任务书 **DEFERRED**，交给用户自己装 APK 点（三步见下）。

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
  回到 `idle` 并写明「没有屏幕录制授权」，不启动服务。当前占位帧源不采集，所以返回 false。

## 测试与证据

`./gradlew :app:testDebugUnitTest --rerun-tasks`（合并 main 后的树）：**1222 / 0 / 3**。
相对开工基线 1162/0/3 增加 60：本线程新增 54（53 条 `net.host.*` + 1 条被控能力表断言），
另外 6 条来自合并进来的 main（NYCD-196 日志页/日志盒用例）。

新增用例覆盖：

- `HostSessionTest`（10）：真 TLS 1.3 协商、客户端 `verifiedPin ==` 被控端指纹、真 SRP 成功、
  配对码错误 `AUTH_FAILED` 且监听继续、无配对码构造即拒绝、帧逐字节下发、输入落到假注入端
  （坐标/按钮/按键/滚轮/releaseAll）、摄像头/麦克风未授权回 Denied、采集端报错保留原因、
  断开后端口不可达且 releaseAll/停帧源、降规格转发、nonce 重放窗口。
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

门禁（本树，收尾值）：

- `python tools/ci/runall.py` → **10/10**；dup `tokens=21671 cap=21950 headroom=279`，
  `input_digest=07d89e86a8bd`。ratchet 判 stale（基线 821cdc3dbf94 来自 main，本分支改了代码），
  **未改基线/阈值**，按 print 的提示交下一次 `--update-baseline` 处理。
- `python tools/ci/runall.py --selftest` → **44/44**。
- `python protocol/codegen/gen.py --check` → `12 file(s) up to date (schema_rev=25, messages=55, errors=34)`。

## 真机三步验法（用户自己点，DEFERRED）

1. 装 APK（路径与 sha256 见文末）→ 首页「被控端」→ 直连：记下**端口 / 配对码 / 会话指纹**，
   点「允许被控（开始等待连接）」。首次会请求通知权限；同意后状态应为「等待连接 · 端口 7812」，
   通知栏出现「NYCDesk 被控中 · 点按断开」。
   （192 接入后这里会先弹屏幕录制授权；当前构建不采集画面，所以不会弹。）
2. 桌面主控端用「直连」填手机 IP:端口 + 那个配对码连接。预期：主控端完成 TLS + SRP，
   手机状态变「被控中 · <设备名>」。**当前构建没有画面与输入**（192/193 未接），
   这一步只验证握手与状态；画面/操作要等它们交回。
3. 下拉通知栏点「NYCDesk 被控中 · 点按断开」→ 手机回到「未开启」，通知消失；
   此时从桌面再连同一端口应连接失败（端口已关）。配对码已换新，旧码不再可用。

日志：`adb logcat -s nycdesk NycDeskMain`（不出现配对码/pin/画面内容）。

## 未验证 / 明确不做的

- **真机 DEFERRED**：Keystore 生成的 EC 私钥走 TLS 1.3 服务端、Conscrypt 对自签证书的接受、
  Android 14 的 `startForeground(mediaProjection)`、MIUI 前台保活——都未在手机上点过。
- 192 的采集/编码、193 的注入/信令注册未做（占位实现明确报不可用）。
- 没有实现 `session.stats`/`video_feedback` 的自适应消费（本批只做输入/媒体/授权/断开子集）；
  未知消息只回一条非致命 `VERSION_UNSUPPORTED`，不发明新消息。
- 入站连接历史仍是空表（本版不落盘记录，避免把配对码/地址写进历史）。

## 三问（增删内容前）

三问：必须=是；客户需要=是；缺了达不到要求=是（被控端是用户 2026-12-08 明确要开的功能；
TLS/SRP/前台服务/断开入口都是它的硬前提）。

## 交接给 192 / 193 的一行接线

```kotlin
// 192：MainActivity.onCreate 里
hostEngine.frames = object : HostEngine.HostFrames {
    override fun needsUserConsent() = true
    override fun create(projection: Intent?) = AndroidFrameSource(this@MainActivity, projection)
}
// 193：
hostEngine.inputSink = AccessibilityInputSink(this)
```

## 分支 + head sha + 测试数字

- 分支：`feat/android-host-session`
- 代码提交：`7f697019d03a34c766d3b7e8f736e3d1854a0a7c`（其后两次提交只改本报告，分支 head 见 `git log -1`）
- Android 单测：**1222 / 0 / 3**（`testDebugUnitTest --rerun-tasks`，合并 main 后实测）
- APK（debug，含本提交）：**保留副本** `C:/Users/DHL/.capy/work/nycd191/app-debug.apk`
  （构建原位置是 worktree 里的 `apps/android/app/build/outputs/apk/debug/app-debug.apk`；worktree 按规程删除，
  副本与构建产物 sha 一致）。sha256 `3d9e75dab9ac93b4f046ef98996707481466efb4d661f4e0ea98b75422182182`
  （前 16 位 `3d9e75dab9ac93b4`），**1,740,263 字节**，`versionName 0.4.1 / versionCode 401`。
  重建：`git checkout feat/android-host-session` 后 `./gradlew :app:assembleDebug`。
- 门禁：10/10；selftest 44/44；`gen.py --check` 12 文件 up to date
- 合并：`a4486703`（main 956f5cab；日志页/日志盒一律保留 main 版本）
