package com.nycdesk.app.media

import android.content.Context
import android.media.projection.MediaProjection
import android.view.Surface
import com.nycdesk.app.net.host.EncodedFrame
import com.nycdesk.app.net.host.FrameSource

/**
 * 被控端的三路媒体拼装：屏幕采集 + H.264 编码 + 麦克风采集，实现会话宿主的 [FrameSource]。
 *
 * 为什么这一层不碰 `MediaProjection` 的申请：系统授权必须由**前台服务**发起
 * （Android 14 起还要求 `foregroundServiceType=mediaProjection` 的 FGS 先起来），
 * 那是会话宿主（`net/host`）的职责。这里只接收一个「拿得到就返回、拿不到返回 null」的
 * 供应函数，[needsUserConsent] 直接由它回答——UI 据此决定要不要先弹系统对话框。
 *
 * 三路的分工：
 *   * 屏幕 → [ScreenCapture] + [VideoEncoder]，`streamId=0`，走 [FrameSource] 的 sink；
 *   * 麦克风 → [AudioCapture]，`streamId=3`（[MediaStreams.AUDIO]），走 [audioSink]。
 *     音频不能塞进 [EncodedFrame]（那是 Annex-B H.264 的容器），所以单独一个出口；
 *   * 摄像头 → **本版未交付**，见 [CAMERA_SUPPORTED]。
 *
 * **本版未交付**：生产路径只采集屏幕。麦克风/摄像头链路没有接线——[updateGrants] 没有调用方
 * （授权 UI 未接）、[audioSink] 没有赋值、[AudioCapture] 与 [MediaGrantGate] 只有单测驱动；
 * 能力位 [CAMERA_SUPPORTED]/[AUDIO_SUPPORTED] 恒 false 并如实上报，不要改成 true。
 *
 * 授权：麦克风/摄像头只由 [updateGrants] 打开，关闭立刻停。[MediaGrantGate] 是唯一入口，
 * 所以「授权关着但麦克风在录」在这条路径上不可能发生。
 */
class AndroidFrameSource(
    context: Context,
    private val projectionProvider: () -> MediaProjection?,
) : FrameSource {
    private val appContext = context.applicationContext
    private val gate = MediaGrantGate(::onGrantSwitched)

    private var quality = VideoQuality()
    private var sink: ((EncodedFrame) -> Unit)? = null
    private var reporter: (String) -> Unit = {}
    private var state: CaptureState? = null
    private var screen: ScreenCapture? = null
    private var encoder: VideoEncoder? = null
    private var audio: AudioCapture? = null
    private var pendingSurface: Surface? = null
    private var running = false

    /**
     * PCM 块出口（48 kHz/16 bit/单声道，10 ms 一块）。
     *
     * **本版未交付**：生产代码没有任何地方给 [audioSink] 赋值，所以即使 [AudioCapture] 起来，
     * PCM 块也没有出口；协议里音频帧是 AAC，还缺编码这一跳（见 [AUDIO_SUPPORTED]）。
     * 接线方要接的是音频编码，不是把 PCM 当媒体帧发出去——对端解不出声音。
     */
    var audioSink: ((AudioPcmBlock) -> Unit)? = null

    /** 当前生效的编码参数（接线方打日志/回报 `session.stats.target_*` 用）。 */
    val currentSpec: VideoFormatSpec? get() = encoder?.currentSpec

    /** 系统授权是否还缺着（[CapturePhase.Revoked] 之后即使拿着旧 projection 也返回 true）。 */
    override fun needsUserConsent(): Boolean =
        projectionProvider() == null || state?.consentRequired == true

    /**
     * **本版未交付**：生产代码没有调用方（被控端媒体授权 UI 未接），只有单测直接驱动
     * [MediaGrantGate]；能力位 [CAMERA_SUPPORTED]/[AUDIO_SUPPORTED] 恒 false。
     */
    fun updateGrants(grants: MediaGrants) = gate.update(grants)

    override fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit) {
        if (running) return
        this.sink = sink
        this.reporter = onError
        val projection = projectionProvider()
        if (projection == null) {
            onError(MISSING_CONSENT)
            return
        }
        val captureState = CaptureState(::reportAndStop)
        state = captureState
        try {
            val screenCapture = ScreenCapture(appContext, projection, ::onSourceSizeChanged, ::onProjectionRevoked)
            screen = screenCapture
            val sourceSize = screenCapture.sourceSize()
            if (sourceSize.width < 2 || sourceSize.height < 2) {
                throw IllegalStateException("取不到屏幕尺寸（没有可镜像的显示？）")
            }
            val spec = specFor(sourceSize)
            val videoEncoder = VideoEncoder(::onInputSurfaceChanged, ::reportAndStop)
            encoder = videoEncoder
            if (!videoEncoder.start(spec, ::emit)) {
                throw IllegalStateException("H.264 编码器启动失败")
            }
            val surface = pendingSurface ?: throw IllegalStateException("编码器没有给出输入 Surface")
            if (!screenCapture.start(surface, spec.size)) {
                throw IllegalStateException("创建虚拟显示器失败（授权可能已被撤销）")
            }
            running = true
            captureState.markCapturing()
            startAudioIfAllowed()
            if (gate.allows(MediaStream.Camera)) reporter(CAMERA_UNSUPPORTED)
        } catch (t: Throwable) {
            captureState.markFailed(t.message ?: "屏幕采集启动失败")
        }
    }

    override fun stop() {
        running = false
        stopAudio()
        // 先撤 VirtualDisplay 再释放编码器：反过来的话，系统会往一个已释放的 BufferQueue 投帧。
        screen?.stop()
        screen = null
        encoder?.stop()
        encoder = null
        pendingSurface = null
        sink = null
        state?.markStopped()
    }

    /** 主控端要求降规格。不许抛（协议入口）——失败只会体现在「画面还是旧规格」上，并已上报。 */
    override fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int) {
        quality = VideoQuality(maxWidth, fps, bitrateKbps).sanitized()
        if (!running) return
        val sourceSize = screen?.sourceSize() ?: return
        runCatching { applyGeometry(sourceSize) }
    }

    private fun specFor(sourceSize: VideoSize): VideoFormatSpec =
        VideoFormatSpecs.forQuality(ScreenGeometry.captureSize(sourceSize, quality.sanitized().maxWidth), quality)

    private fun applyGeometry(sourceSize: VideoSize) {
        val spec = specFor(sourceSize)
        if (encoder?.currentSpec == spec) return
        // 重建编码器会经 [onInputSurfaceChanged] 把新 Surface 接上；尺寸随后一并落到 VirtualDisplay。
        if (encoder?.updateSpec(spec) == true) screen?.resize(spec.size)
    }

    private fun onInputSurfaceChanged(surface: Surface) {
        pendingSurface = surface
        if (running) screen?.retarget(surface)
    }

    private fun onSourceSizeChanged(size: VideoSize) {
        if (!running) return
        applyGeometry(size)
    }

    private fun onProjectionRevoked() {
        // 让状态机决定要不要上报与收尾：重复回调只会被它吸收一次。
        state?.markProjectionRevoked()
    }

    private fun reportAndStop(reason: String) {
        stop()
        reporter(reason)
    }

    private fun emit(frame: EncodedFrame) {
        sink?.invoke(frame)
    }

    private fun emitAudio(block: AudioPcmBlock) {
        audioSink?.invoke(block)
    }

    private fun startAudioIfAllowed() {
        if (!running) return
        if (!gate.allows(MediaStream.Audio)) return
        if (audio != null) return
        // 麦克风失败只上报、不掐视频：摄像头/麦克风是附加能力，坏了不该让屏幕这一路跟着断。
        val capture = AudioCapture(::emitAudio) { reason -> reporter(reason) }
        if (capture.start()) {
            audio = capture
        } else {
            capture.stop()
        }
    }

    private fun stopAudio() {
        audio?.stop()
        audio = null
    }

    private fun onGrantSwitched(stream: MediaStream, enabled: Boolean) {
        when (stream) {
            MediaStream.Audio -> if (enabled) startAudioIfAllowed() else stopAudio()
            MediaStream.Camera -> if (enabled) reporter(CAMERA_UNSUPPORTED)
        }
    }

    companion object {
        const val MISSING_CONSENT = "缺少屏幕共享授权（MediaProjection），需要用户先同意录屏"

        const val CAMERA_UNSUPPORTED =
            "摄像头这一路本批未交付（capability.camera=0）：被控端目前只采集屏幕与麦克风"

        /**
         * 摄像头能力：**本版未交付**。接线方必须据此上报 `capability.camera=0`，
         * 不要因为我们有个开关就说支持——主控端会按能力位去请求 `camera_start`，
         * 报 1 而实际起不来，用户看到的是「一直正在启动」。
         */
        const val CAMERA_SUPPORTED = false

        /**
         * 音频能力：**本版未交付**。只到 PCM 采集，协议要的是 AAC 帧，还没有编码器；
         * 而且 `audioSink` 无赋值、`updateGrants` 无调用方。所以 `capability` 里**不要**报音频，
         * 除非接线方自己补上了 AAC 那一跳与授权 UI。
         */
        const val AUDIO_SUPPORTED = false
    }
}
