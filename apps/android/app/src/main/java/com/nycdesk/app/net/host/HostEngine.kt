package com.nycdesk.app.net.host

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.os.Handler
import android.os.Looper
import android.util.Log
import com.nycdesk.app.clipboard.AndroidClipboardBackend
import java.util.concurrent.Executors

/**
 * 被控端的进程级编排：把前台服务、证书身份、会话、状态机串起来。
 *
 * 分层：
 * - [HostUiController] 只有状态与文案（纯 Kotlin，可单测）；
 * - [HostSession] 只有协议（TLS/SRP/媒体/输入，可直接用本地 socket 测）；
 * - 本类负责 Android 侧那几件无法单测的事：Keystore、前台服务、MediaProjection 授权结果。
 *
 * 线程模型：
 * - 所有状态机转移都在**主线程**（UI 直接读 [snapshot]）；
 * - Keystore 生成、端口绑定、会话收尾在单线程 [io] 上跑，完成后 post 回主线程；
 * - 每次启动有一个 [generation] 票据：用户启动后立刻又断开时，迟到的启动结果必须被丢弃，
 *   否则会出现"界面显示未开启、端口却真的在监听"。
 *
 * 采集与注入由外部注入（[frames] / [inputSink]）：由 `MainActivity.onCreate` 注入；
 * 默认占位仅兜底/测试。
 */
class HostEngine private constructor(private val context: Context) {

    /** 采集端的工厂：知道"要不要先弹授权"与"拿到授权结果后怎么建帧源"。 */
    interface HostFrames {
        fun needsUserConsent(): Boolean
        fun create(projectionData: Intent?): FrameSource
    }

    val controller = HostUiController()

    /** 状态变化回调（主线程）。UI 在这里重画，不要在里面做 I/O。 */
    var onChanged: (() -> Unit)? = null

    var frames: HostFrames = NullHostFrames
    var inputSink: InputSink = UnavailableInputSink()
    var identityStore: HostIdentityStore = AndroidHostIdentityStore(context)

    private val main = Handler(Looper.getMainLooper())
    private val io = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "nycdesk-host-engine").apply { isDaemon = true }
    }

    @Volatile private var session: HostSession? = null
    @Volatile private var identity: HostIdentity? = null
    @Volatile private var identityError: String? = null
    private var projectionData: Intent? = null
    private var generation = 0

    init {
        loadIdentity()
    }

    fun snapshot(): HostUiController.Snapshot = controller.snapshot()

    fun needsProjectionConsent(): Boolean = frames.needsUserConsent()

    /**
     * 进入「等系统授权」状态（Activity 随后弹 MediaProjection 对话框）。
     *
     * 单独一步而不是塞进 [start]：授权结果回来之后才真正建会话，而这段时间界面必须
     * 显示「等待系统授权」，否则用户会以为点了没反应。
     */
    fun requestConsent(): Boolean {
        if (!controller.beginConsent()) return false
        publish()
        return true
    }

    /** 用户改了启动参数（端口/配对码/连接方式）：清掉上一次启动失败的原因并通知界面重画。 */
    fun clearFailure() {
        if (controller.clearFailure()) publish()
    }

    /** 注入端不可用时的原因；null = 可用。界面必须把它显示出来。 */
    fun inputUnavailableReason(): String? =
        if (inputSink.isReady()) null else inputSink.notReadyReason()

    /**
     * MediaProjection 授权结果（`Activity.onActivityResult`）。
     *
     * 返回 true = 授权可用；false = 用户/系统拒绝，状态机已经回到 IDLE 并写清原因。
     * 拒绝不是"再试一次"：屏幕录制授权只能由用户在系统对话框里给。
     */
    fun onProjectionResult(resultCode: Int, data: Intent?): Boolean {
        if (resultCode == Activity.RESULT_OK && data != null) {
            projectionData = data
            return true
        }
        projectionData = null
        controller.consentDenied(HostTexts.CONSENT_DENIED)
        publish()
        return false
    }

    /**
     * 启动被控（主线程调用，且 Activity 可见——前台服务只能在可见时启动）。
     *
     * @param allowCamera/allowMicrophone 本次会话的媒体授权。产品上恒定 `true`
     *   （用户 2026-12-10：三项全部默认开启、不设关闭选项）；保留这两个参数是为了让
     *   拒绝路径仍可被单测覆盖，也为了协议侧如实上报 `camera_authorization` / `audio_authorization`。
     */
    fun start(
        port: Int,
        pairCode: String,
        allowCamera: Boolean,
        allowMicrophone: Boolean,
        cameraSupported: Boolean = false,
        audioSupported: Boolean = false,
    ): Boolean {
        val normalized = HostSrp.normalize(pairCode)
        if (normalized.isEmpty()) {
            controller.fail(
                if (pairCode.isBlank()) HostTexts.PAIR_CODE_REQUIRED
                else "配对码格式不对（需 6 或 8 位字母数字）",
            )
            publish()
            return false
        }
        if (!controller.beginStart(normalized)) return false
        publish()

        val metrics = context.resources.displayMetrics
        val config = HostSession.Config(
            port = port,
            pairCode = normalized,
            allowCamera = allowCamera,
            allowMicrophone = allowMicrophone,
            cameraSupported = cameraSupported,
            audioSupported = audioSupported,
            displayWidth = metrics.widthPixels.coerceAtLeast(1),
            displayHeight = metrics.heightPixels.coerceAtLeast(1),
            displayDensity = metrics.density.takeIf { it > 0f } ?: 1f,
        )
        val projection = projectionData
        HostService.start(context, projectionGranted = projection != null, port = port)
        val ticket = ++generation
        io.execute { launch(ticket, config, projection) }
        return true
    }

    private fun launch(ticket: Int, config: HostSession.Config, projection: Intent?) {
        try {
            val id = identity ?: identityStore.loadOrCreate().also { identity = it }
                .also { identityError = null }
            if (ticket != generation) return
            val source = frames.create(projection)
            val clipboardBackend = AndroidClipboardBackend(context)
            val created = try {
                HostSession(
                    config = config,
                    identity = id,
                    frames = source,
                    input = inputSink,
                    listener = listenerFor(ticket),
                    clipboardBackend = clipboardBackend,
                )
            } catch (e: Exception) {
                clipboardBackend.close()
                throw e
            }
            try {
                created.start()
            } catch (e: Exception) {
                clipboardBackend.close()
                throw e
            }
            session = created
            if (ticket != generation) {
                // 用户在这几十毫秒里点了断开：端口刚绑上就必须立刻关掉。
                created.stop()
                session = null
                return
            }
            post {
                if (ticket != generation) return@post
                controller.setFingerprint(id.fingerprintHex)
                controller.listening(created.boundPortOrZero)
            }
        } catch (e: Exception) {
            val message = friendlyStartError(e)
            post {
                if (ticket != generation) return@post
                controller.fail(message)
                HostService.stop(context)
            }
        }
    }

    /** 用户断开（界面按钮或通知）。幂等；端口与注入能力在会话收尾里释放。 */
    fun stopByUser(reason: String = HostTexts.BUTTON_STOP) {
        if (controller.snapshot().state == HostUiController.State.IDLE) {
            HostService.stop(context)
            return
        }
        controller.stopRequested()
        publish()
        generation++
        val current = session
        session = null
        io.execute {
            runCatching { current?.stop() }
            post { controller.stopped(reason) }
        }
        HostService.stop(context)
    }

    private fun listenerFor(ticket: Int): HostSession.Listener = object : HostSession.Listener {

        override fun onListening(port: Int, fingerprintHex: String) = Unit

        override fun onClientConnected(deviceLabel: String, platform: String) {
            post {
                if (ticket != generation) return@post
                controller.clientConnected(
                    if (platform.isBlank()) deviceLabel else "$deviceLabel（$platform）",
                )
            }
        }

        override fun onClientClosed(reason: String) {
            post {
                if (ticket != generation) return@post
                // 会话结束 = 这张屏幕录制授权用完了。端口必须跟着关，状态回 IDLE 并留下
                // 「要再次被控请重新允许」的出路；留在 WAITING 会让下一次连接必然失败。
                controller.clientClosed(
                    "会话已结束：$reason。要再次被控请重新点「允许被控」（会重新请求屏幕录制授权）。",
                )
                HostService.stop(context)
                generation++
                val current = session
                session = null
                io.execute { runCatching { current?.stop() } }
            }
        }

        override fun onClientRejected(reason: String) {
            post {
                if (ticket != generation) return@post
                controller.clientRejected(reason)
            }
        }
    }

    private fun loadIdentity() {
        io.execute {
            try {
                val loaded = identityStore.loadOrCreate()
                identity = loaded
                identityError = null
                post { controller.setFingerprint(loaded.fingerprintHex) }
            } catch (e: Exception) {
                val message = "会话证书不可用"
                identityError = message
                Log.w(TAG, "host.identity.error $message（${e.javaClass.simpleName}: ${e.message.orEmpty()}）")
                post { controller.setFingerprint("") }
            }
        }
    }

    private fun friendlyStartError(error: Exception): String {
        if (error is HostSessionException) return error.message ?: "启动失败"
        identityError?.let { return it }
        val detail = error.message.orEmpty().trim()
        return if (detail.isEmpty()) "启动失败" else "启动失败：$detail"
    }

    private fun publish() {
        onChanged?.invoke()
    }

    private fun post(block: () -> Unit) {
        main.post {
            block()
            onChanged?.invoke()
        }
    }

    companion object {
        private const val TAG = "nycdesk"

        @Volatile
        private var shared: HostEngine? = null

        /** 进程级单例：Activity、前台服务、通知动作读的是同一个状态机。 */
        fun get(context: Context): HostEngine =
            shared ?: synchronized(this) {
                shared ?: HostEngine(context.applicationContext).also { shared = it }
            }
    }
}

/** 采集端未接入时的工厂：无帧、不请求屏幕录制授权。 */
object NullHostFrames : HostEngine.HostFrames {
    override fun needsUserConsent(): Boolean = false
    override fun create(projectionData: Intent?): FrameSource = NullFrameSource()
}
