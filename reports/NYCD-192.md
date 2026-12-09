# NYCD-192 Android 被控端 · 屏幕采集与 H.264 编码

分支 `feat/nycd-192-android-host-media`，head `ce39e866`（合并 main `956f5cab` 之后）。
范围：`apps/android/app/src/main/java/com/nycdesk/app/media/**` + 对应测试；
另有一个按规格逐字落地的 `net/host/FrameSource.kt`（见 §4.1）。

## 0. 结论

| 项 | 结果 |
|---|---|
| 屏幕采集（MediaProjection + VirtualDisplay） | 已实现；旋转/分辨率变化、系统撤销都走状态机 |
| H.264 编码（`avc` / `COLOR_FormatSurface` / 2 s 关键帧 / VBR / Annex-B） | 已实现；关键帧缺 SPS/PPS 时前置 |
| `updateQuality` 降规格 | **真的重建编码器**（不是改字段假装接受） |
| 麦克风采集 | 已实现（48 kHz/16 bit/单声道/10 ms 块，streamId=3），只在授权开启时起、关掉立刻停 |
| 摄像头 | **未交付**，`capability.camera = 0` |
| 音频上协议 | **未交付 AAC 编码** → `AUDIO_SUPPORTED = false`，接线方不要报音频能力 |
| 真机验证 | **DEFERRED**（装配在 191，见 §5） |
| 单测 | **1237 / 0 failed / 3 skipped**（基线 1162，本批 +69，main 合并带入 +6） |
| 门禁 | 10/10 PASS；`--selftest` 44/44；`gen.py --check` 12 文件 up to date |
| APK | `apps/android/app/build/outputs/apk/debug/app-debug.apk`，1894089 字节，sha256 前 16 = `3ad96859fdb9e89a` |

## 1. 改了什么（file:line）

新增（生产代码 1383 行）：

| 文件 | 行 | 职责 |
|---|---|---|
| `media/ScreenCapture.kt` | 152 | `MediaProjection` → `VirtualDisplay` → 编码器 Surface；`onStop` 撤销回调（:47）；`retarget`（:96）/`resize`（:103）供重建后用 |
| `media/VideoEncoder.kt` | 206 | `MediaCodec` AVC surface 输入；Annex-B 输出 + 参数集前缀；重建后立刻要 IDR |
| `media/AudioCapture.kt` | 134 | `AudioRecord` 采集，10 ms 一块；`stop()` 同步 join 并释放设备 |
| `media/AndroidFrameSource.kt` | 200 | 实现 `FrameSource`；`needsUserConsent`（:55）、`start`（:60）、`updateQuality`（:111）、能力常量（:192/:198） |
| `media/ScreenGeometry.kt` | 93 | `VideoQuality` 夹取（:20）+ 采集尺寸换算（:81） |
| `media/VideoFormatSpec.kt` | 80 | 宽/高/帧率/码率 → `MediaFormat` 键值 |
| `media/AnnexB.kt` | 220 | 起始码扫描、csd→前缀（:87）、关键帧前缀补全（:100）、`ParameterSetCache`（:165） |
| `media/VideoCodecSlot.kt` | 70 | 「参数变了才重建、且先接新后拆旧」的判据（:48） |
| `media/CaptureState.kt` | 71 | 采集相位状态机；撤销上报一次（:46） |
| `media/MediaGrants.kt` | 60 | 授权 → 音频/摄像头启停闸门（:40） |
| `media/AudioSpec.kt` | 77 | 音频口径 + 码率夹取（:31）+ 块时间戳（:57） |
| `net/host/FrameSource.kt` | 20 | 规格里的接口（占位，见 §4.1） |

测试（843 行，7 个文件 + 1 份夹具）：`AnnexBTest`(18) `VideoFormatSpecTest`(9) `ScreenGeometryTest`(11)
`CaptureStateTest`(9) `MediaGrantGateTest`(9) `AudioSpecTest`(6) `VideoCodecSlotTest`(7)，夹具 `AnnexBFixtures.kt`。

## 2. 根因与设计取舍（为什么这样写）

1. **`updateQuality` 必须重建编码器**：`MediaCodec` 没有在线改宽高/帧率的接口；只改码率时的
   `PARAMETER_KEY_VIDEO_BITRATE` 文档里就是**提示**，部分设备静默忽略。走那条近路等于「同一条
   `updateQuality` 有两种行为，其中一种经常什么都不做」——那正是任务书里要防的「假装接受」。
   代价是重建时两三帧的黑，换来的是「主控端要什么，看到的码率/分辨率就是什么」。
2. **重建顺序：先开新 → 改指 VirtualDisplay → 再释放旧的**（`VideoCodecSlot.ensure`）。反过来的话
   系统会在这段时间往已释放的 BufferQueue 投帧：花屏/崩溃，没有任何一条可读错误。
3. **按长边夹分辨率，不按宽度**：`session.config` 的 `max_width` 在桌面语义里就是长边（横屏宽度）。
   手机竖屏 1080×2400 若按「宽 1920」夹会**放大**成 1920×4266（原生 3.16 倍像素），编码器直接起不来，
   而失败点看起来像「不支持这个分辨率」。按长边夹：竖屏 864×1920、横屏 1920×864，开销一致。
4. **Annex-B 前缀必须自己补**：`MediaCodec` 把参数集放在 `csd-0/csd-1`（**裸 NAL**，不带起始码），
   输出流里第一个 IDR 带不带是厂商行为，**重建之后**更不可预期。不带的时候对端解不出这一帧，
   用户看到黑屏而链路上零错误（对照 `native/common/include/nycdesk/media/encoder.hpp:17` 的契约）。
   另外请求了 `KEY_PREPEND_HEADER_TO_SYNC_FRAMES=1` 作为附加保证，但它只是提示，真保证在
   `AnnexB.ensureParameterSets`。
5. **撤销 → 状态机（`CaptureState`）**：撤销后 `VirtualDisplay` 对象还在但不产帧。不流转的话
   主控端以为还在流、被控端 UI 以为还在共享 = 静默黑屏。撤销只上报一次（`onStop` 与收尾会紧挨着触发），
   且撤销后的 `stop()` **不许**把「需要重新授权」洗掉（同一个 projection 永久失效）。
6. **授权闸门单列（`MediaGrantGate`）**：启停若散落在 UI 回调里，任何一处忘了判授权就是
   「开关关着但录音指示器亮」。闸门是唯一入口，授权关着时它一个 start 都不发；只在**变化**时动作
   （页面重建/重协商会重发同一份授权，重开麦克风会「咔」一声并丢一块音频）。
7. **音频时间戳按累计采样数取整**（`AudioBlockClock`）：44100/480 除不尽，逐块累加的误差到第 1000 块
   就是上百毫秒；按采样数取整误差永远 ≤ 半毫秒且不累积。与原生 `audio_timing.hpp` 同一公式。
8. **开发中真正踩到的坑**：4 字节起始码的前导 0 在扫描时会算进**前一个** NAL，于是「从 csd 抄到的 SPS」
   与「从码流抄到的 SPS」差一个 `0x00`，缓存把「没变」误判成「变了」。修法：`AnnexB.nalBody` 剥掉尾部
   `zero_8bits`（H.264 允许丢；RBSP 收尾位一定非零）。这条只在单测里能发现——真机上它表现为
   「参数集缓存一直失效」，肉眼看不出。

## 3. 验证

### 3.1 单测（合并后的树，`main 956f5cab` 已并入）

```
cd apps/android && ./gradlew :app:testDebugUnitTest --rerun-tasks
tests 1237 failures 0 errors 0 skipped 3      （基线 1162/0/3；本批 +69，main 带入 +6）
```

### 3.2 新断言「怎么让它红过」（变异实验）

一次打 7 处变异（跑完已还原，`cmp` 逐文件确认），**14 条**用例变红；第 8 处单跑 **1 条**变红：

| 变异 | 变红的用例 |
|---|---|
| `ensureParameterSets` 恒返回原帧 | `AnnexBTest.keyframeWithoutParameterSetsGetsPrefix` |
| `VideoCodecSlot.ensure` 恒返回 false（永不重建） | `VideoCodecSlotTest` × 4（bitrateOnlyChange / newSurfaceBeforeRelease / failedRebuild / resolutionSwap） |
| `markProjectionRevoked` 不上报 | `CaptureStateTest` × 3（revokedProjects… / revocationIsReportedOnlyOnce / stoppingAfterRevocationKeepsConsentRequired） |
| `bitrateBps` 漏乘 1000 | `VideoFormatSpecTest` × 2（mapsWidthHeight… / unsanitizedQuality…） |
| `captureSize` 按宽度夹 | `ScreenGeometryTest` × 3（portraitCappedByLongEdge / lowerCapScaled / oddSizes…） |
| `AudioSpec.clampKbps` 直接返回入参 | `AudioSpecTest.bitrateClampMatchesNativeRule` |
| 授权闸门无条件下发音频 start | `MediaGrantGateTest.cameraGrantWithoutMicrophoneNeverStartsAudio` |

**没有红的（如实记）**：把 `MediaGrantGate.update()` 里「相同授权直接 return」那行删掉**不会红**——
真正的去重是逐路字段比较（`previous.microphone != next.microphone`），那行只是省一次比较。
它不是我任何断言的判据。

### 3.3 门禁（合并后的树）

```
python tools/ci/runall.py            → 10/10 PASS
  dup ratio=0.014345 cap=21776(ratio) headroom=950 blocks=10 input_digest=bf3b219d8d40 ratchet[stale]
  boundary files=189 violations=0   secret leaks=0   trustpin violations=0   authgate 40/40   metrics reuse=0.7077
python tools/ci/runall.py --selftest → SELFTEST 44/44 DETECTED -> OK
python protocol/codegen/gen.py --check → codegen check: 12 file(s) up to date (schema_rev=25)
```

dup 的 `ratchet[stale]` 是「代码变了、旧基线不可比」的正常提示；重签基线是合并动作，留给 Captain
（本批没动 `tools/ci/**`）。

### 3.4 APK

```
cd apps/android && ./gradlew :app:assembleDebug
app-debug.apk  1894089 字节  sha256=3ad96859fdb9e89a48d617aefa44e19068f9c23890a43c0210eac29ef63e36c7
```

**这个 APK 里 media 类没有调用者**（191 的宿主还没落地），装上去不会出现被控入口。

## 4. 未交付 / 需要别人接的部分

### 4.1 `net/host/FrameSource.kt` 占位（已与 191 分支对齐，合并零冲突）

`net/host/` 在 main 上不存在，而 `media/**` 要按它的签名编译、要能在 JVM 单测里跑，所以我先按规格
逐字落了这一个文件。**后来发现 191 已在本地分支 `feat/android-host-session`（head `7f697019`）上落地了
完整 `net/host/**`**，其 `FrameSource`/`EncodedFrame` 与规格逐字一致、和我的占位只差 KDoc。
于是我把占位文件换成了**191 的原文**（`diff` 逐字节相同，提交 `ce39e866`）——191 合进 main 时
这个文件零差异，不需要人工解冲突。不碰 `net/host/**` 其它任何东西。

### 4.1.1 191 接线片段（`getMediaProjection` 目前全仓无人调用）

191 的接缝是 `HostEngine.HostFrames { needsUserConsent(); create(projectionData: Intent?) }`，
而 `getMediaProjection(resultCode, data)` 还没有任何调用者。按 191 的写法（`projectionData` 非空即
`RESULT_OK`，且 `HostService` 已在 `launch()` 之前起来）补一个工厂即可：

```kotlin
class AndroidHostFrames(private val context: Context) : HostEngine.HostFrames {
    // 每次开会话都重新要一次系统授权：授权只在本进程本次会话内有效（规格 §3），
    // 撤销之后旧 projection 永久失效，复用只会再黑一次。
    override fun needsUserConsent(): Boolean = true

    override fun create(projectionData: Intent?): FrameSource {
        val data = projectionData ?: return AndroidFrameSource(context) { null }
        val manager = context.getSystemService(MediaProjectionManager::class.java)
            ?: return AndroidFrameSource(context) { null }
        val projection = runCatching {
            manager.getMediaProjection(Activity.RESULT_OK, data)
        }.getOrNull()
        // 拿不到就把 null 交给帧源：start() 会以「缺少屏幕共享授权」上报，不静默。
        return AndroidFrameSource(context) { projection }
    }
}
```

接线一行：`hostEngine.frames = AndroidHostFrames(this)`（`MainActivity` 是 191 的文件）。
摄像头/麦克风开关由 `AndroidFrameSource.updateGrants(MediaGrants(...))` 下发；`audioSink` 接 AAC（§4.3）。

### 4.2 摄像头：本批不做，`capability.camera = 0`

`AndroidFrameSource.CAMERA_SUPPORTED = false`（:192）。评估理由：
- Camera2 取景 → 第二路 `MediaCodec`（`streamId=1`）要真机逐项验（会话重配、旋转、切前后摄、
  与屏幕那路抢 Surface），本批无法验证——交上去只能是半成品；
- 协议侧 `camera_list/camera_start/camera_state` 的接线在 191/193 的范围里，本端先把能力位报 0，
  主控端就不会发 `camera_start`，不会出现「一直正在启动」。
授权开关打开时 `AndroidFrameSource` 会**明确上报**「摄像头这一路本批未交付」，不静默。

### 4.3 音频：只到 PCM，没有 AAC

协议里音频帧是 AAC（`native/common/include/nycdesk/media/audio_encoder.hpp`），本批只做了
`AudioRecord` 采集（48 kHz/16 bit/单声道/10 ms，`streamId=3`，`startMs/durationMs` 已按协议口径算好）。
所以 `AUDIO_SUPPORTED = false`（:198）。接线方若要报音频能力，得先补 `MediaCodec` 的 AAC-LC 那一跳；
`AndroidFrameSource.audioSink` 是留下接那一跳的出口。

### 4.4 191 接线时必须补的（不在本线程权限内）

1. **Manifest**：`RECORD_AUDIO`（麦克风）；`FOREGROUND_SERVICE_MEDIA_PROJECTION` +
   `foregroundServiceType="mediaProjection"`。Android 14 起 `getMediaProjection()` 之前必须已有这一档前台服务，
   否则拿到的 projection 一 `createVirtualDisplay` 就抛。
2. **能力的上报**：`h264` 可以报；`camera` / 音频按 §4.2/§4.3 **不要报**。
3. **`audioSink`**：接 AAC 编码 + `MediaHeader(kind=1, streamId=3, duration_ms=…)` 分片。
4. **授权链**：`projectionProvider` 返回 null 时 `needsUserConsent()` 为 true；撤销后即使仍返回旧对象也是 true。

### 4.5 真机验证：DEFERRED（三步验法，交用户自己点）

前置：191 接线完成、装的是上面那个 APK（sha256 前 16 `3ad96859fdb9e89a`）。**不碰任何手机**。

1. **屏幕 + 撤销**：被控页点「允许被控」→ 系统录屏授权 → 桌面主控端连上看到实时画面；转一下手机，
   画面比例正常（不是拉伸/裁切）；下拉通知栏点「停止投屏」→ 被控端**立刻**出现「屏幕共享授权被系统撤销…」，
   主控端画面停住，不出现「还在流但全黑」。
2. **降规格**：主控端切到弱网档（720p/15 fps/1500 kbps）→ 被控端重建一次编码器（`VideoCodecSlot.opens` +1），
   对端看到的分辨率/帧率**真的**变成新值（不是只有 `session.stats` 里的目标值变了）。
3. **媒体授权**：默认全关 → 主控端请求音频被拒（对端见「被控端尚未允许…」）；打开麦克风开关 →
   系统录音指示器亮、关掉 → **立刻**灭；打开摄像头开关 → 被控端明确提示「本批未交付」，不装死。

真机取证建议（用户执行时贴回来）：`adb logcat -s nycd-h264-drain nycd-screen nycd-audio-record`。

## 5. 三问（2026-12-08 规则）

- 这一路内容是必须的吗：**是**（被控端没有屏幕采集，产品目标 §0.2 不成立）。
- 客户需要吗：**是**（「看到手机屏幕的实时画面」就是本功能的全部意义）。
- 没有它软件能达到要求吗：**不能**。摄像头那一路相反——去掉它不影响被控端可用，所以宁可报 0 也不上半成品。

## 6. 收尾

- 分支 + head sha + 测试数字：`feat/nycd-192-android-host-media` @ `ce39e866`（含 `git merge main 956f5cab`），
  单测 **1237 / 0 failed / 3 skipped**，门禁 10/10，selftest 44/44，APK sha256 前 16 `3ad96859fdb9e89a`。
- 未 push、未开 PR（按 CREW 规则）。
- worktree 已删（分支保留）。
