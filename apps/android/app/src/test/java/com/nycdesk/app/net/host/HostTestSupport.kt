package com.nycdesk.app.net.host

import com.nycdesk.app.net.ClipboardBackend
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * 被控端用例的共享夹具（NYCD-191）。
 *
 * 为什么集中在这里：跨端用例、端口用例、输入用例都要「一张真证书 + 一个假帧源 +
 * 一个记账的注入端 + 一个记录回调的监听器」。各写一份的下场是四套夹具对"什么算已连接"
 * 各执一词，而这类断言正是最该统一的（CREW：新测试先找共享夹具，不许复制粘贴）。
 *
 * **记账容器一律用 [CopyOnWriteArrayList]**：记录发生在会话/注入线程，断言发生在测试线程。
 * `Collections.synchronizedList` 只同步单次调用，**它的迭代器不同步**——测试线程在
 * `any { }` 里遍历、会话线程同时 append，就会撞 `ConcurrentModificationException`
 * （Captain 在合并 head 上实测到 1 次）。COW 的迭代器是快照，从结构上消掉这个竞态，
 * 而不是靠"跑得慢一点"。
 */
internal object HostTestCerts {

    /** 一张 EC P-256 的测试身份（与生产 Keystore 走同一套签名算法）。 */
    val ec: HostIdentity by lazy { identity("EC", "secp256r1") }

    /** 一张 RSA 的测试身份：证书构建器两条算法路径都要有证据。 */
    val rsa: HostIdentity by lazy { identity("RSA", "RSA") }

    private fun identity(algorithm: String, parameter: String): HostIdentity {
        val generator = KeyPairGenerator.getInstance(algorithm)
        if (algorithm == "EC") {
            generator.initialize(java.security.spec.ECGenParameterSpec(parameter))
        } else {
            generator.initialize(2048)
        }
        val pair: KeyPair = generator.generateKeyPair()
        val der = HostCertificate.selfSign(pair, subject = "NYCDesk Test Host")
        return HostIdentity.of(pair.private, der)
    }
}

/** 假帧源：测试自己决定什么时候"编出一帧"、什么时候上报采集失败。 */
internal class FakeFrameSource(
    private val consent: Boolean = false,
) : FrameSource {

    @Volatile private var sink: ((EncodedFrame) -> Unit)? = null
    @Volatile private var errors: ((String) -> Unit)? = null

    @Volatile var started: Boolean = false
        private set
    @Volatile var stopped: Int = 0
        private set
    var lastQuality: Triple<Int, Int, Int>? = null
        private set

    override fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit) {
        this.sink = sink
        this.errors = onError
        started = true
    }

    override fun stop() {
        stopped++
    }

    override fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int) {
        lastQuality = Triple(maxWidth, fps, bitrateKbps)
    }

    override fun needsUserConsent(): Boolean = consent

    fun emit(frame: EncodedFrame) {
        sink?.invoke(frame)
    }

    fun fail(message: String) {
        errors?.invoke(message)
    }
}

/** 记账的注入端：每一条调用都留下来，让断言看得到"宿主到底把什么交给了注入方"。 */
internal class RecordingInputSink(
    private val ready: Boolean = true,
    private val reason: String? = null,
) : InputSink {

    data class PointerCall(
        val action: Int,
        val x: Float,
        val y: Float,
        val button: Int,
        val deltaX: Float,
        val deltaY: Float,
    )

    data class KeyCall(val action: Int, val keysym: Int, val text: String?)

    val pointers = CopyOnWriteArrayList<PointerCall>()
    val keys = CopyOnWriteArrayList<KeyCall>()
    val wheels = CopyOnWriteArrayList<Pair<Int, Int>>()

    @Volatile var releaseAlls: Int = 0
        private set

    override fun isReady(): Boolean = ready

    override fun notReadyReason(): String? = reason

    override fun onPointer(action: Int, x: Float, y: Float, button: Int, deltaX: Float, deltaY: Float) {
        pointers += PointerCall(action, x, y, button, deltaX, deltaY)
    }

    override fun onKey(action: Int, keysym: Int, text: String?) {
        keys += KeyCall(action, keysym, text)
    }

    override fun onWheel(deltaX: Int, deltaY: Int) {
        wheels += deltaX to deltaY
    }

    override fun releaseAll() {
        releaseAlls++
    }
}

/** 记录宿主回调；每个关注的时刻各一把闩，测试不必 sleep 猜时序。 */
internal class HostListener : HostSession.Listener {

    val listening = CountDownLatch(1)
    val connected = CountDownLatch(1)
    val closed = CountDownLatch(1)
    val rejected = CountDownLatch(1)

    @Volatile var port: Int = 0
    @Volatile var fingerprint: String = ""
    @Volatile var clientLabel: String = ""
    @Volatile var platform: String = ""
    @Volatile var closeReason: String = ""
    @Volatile var rejectReason: String = ""

    override fun onListening(port: Int, fingerprintHex: String) {
        this.port = port
        fingerprint = fingerprintHex
        listening.countDown()
    }

    override fun onClientConnected(deviceLabel: String, platform: String) {
        clientLabel = deviceLabel
        this.platform = platform
        connected.countDown()
    }

    override fun onClientClosed(reason: String) {
        closeReason = reason
        closed.countDown()
    }

    override fun onClientRejected(reason: String) {
        rejectReason = reason
        rejected.countDown()
    }
}

internal fun await(latch: CountDownLatch, seconds: Long = 8): Boolean =
    latch.await(seconds, TimeUnit.SECONDS)

internal fun waitUntil(timeoutMs: Long = 5_000, condition: () -> Boolean): Boolean {
    val deadline = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < deadline) {
        if (condition()) return true
        Thread.sleep(20)
    }
    return condition()
}

/** 端口是否已经不可达：连得上 = false（被控断开后必须为 false）。 */
internal fun connectionRefused(port: Int): Boolean = try {
    java.net.Socket().use { socket ->
        socket.connect(java.net.InetSocketAddress("127.0.0.1", port), 250)
    }
    false
} catch (_: Exception) {
    true
}

/** 一段最小的"假 H.264"：内容不重要，重要的是字节能原样穿过组帧/分片。 */
internal fun sampleFrame(size: Int = 3_000, keyframe: Boolean = true): EncodedFrame {
    val bytes = ByteArray(size) { index -> ((index * 31 + 7) and 0xFF).toByte() }
    // Annex-B 起始码，让日志/抓包一眼能认出这是码流而不是随机字节。
    bytes[0] = 0
    bytes[1] = 0
    bytes[2] = 0
    bytes[3] = 1
    return EncodedFrame(
        data = bytes,
        keyframe = keyframe,
        ptsUs = 1_700_000_000_000L,
        width = 1080,
        height = 2400,
    )
}

/**
 * 一套完整但**真的**被控端：真 TLS、真 SRP、真端口，只有帧源与注入端是假的。
 *
 * 这就是任务书要的"用假帧源/假注入跑通整条会话"：协议、证书、线程、分片、队列都是生产
 * 代码，测试只替换"画面从哪来"和"输入落到哪"。
 */
internal class HostRig(
    allowCamera: Boolean = false,
    allowMicrophone: Boolean = false,
    inputReady: Boolean = true,
    cameraSupported: Boolean = false,
    extraFrames: FrameSource? = null,
    clipboardBackend: ClipboardBackend? = null,
) {
    val code: String = "ABCD-2345"
    val frames = FakeFrameSource()

    /** 这次会话真正接上的帧源；[extraFrames] 为空时就是 [frames]（测试自己 emit/fail）。 */
    val frameSource: FrameSource = extraFrames ?: frames
    val sink = RecordingInputSink(ready = inputReady)
    val listener = HostListener()
    val session = HostSession(
        config = HostSession.Config(
            port = 0,
            pairCode = code,
            allowCamera = allowCamera,
            allowMicrophone = allowMicrophone,
            cameraSupported = cameraSupported,
            audioSupported = false,
            displayWidth = 1080,
            displayHeight = 2400,
            displayDensity = 2.75f,
            handshakeTimeoutMs = 8_000,
        ),
        identity = HostTestCerts.ec,
        frames = frameSource,
        input = sink,
        listener = listener,
        clipboardBackend = clipboardBackend,
    )

    fun start(): Int {
        session.start()
        check(await(listener.listening)) { "端口没有在预算内绑定" }
        return listener.port
    }

    fun connect(pairingCode: String = code, pin: String? = null, timeoutMs: Int = 6_000):
        com.nycdesk.app.net.SessionClient {
        val client = com.nycdesk.app.net.SessionClient(
            host = "127.0.0.1",
            port = listener.port,
            timeoutMs = timeoutMs,
            pinHex = pin,
            pairingCode = pairingCode,
        )
        client.connect()
        return client
    }

    fun close() {
        session.stop()
    }
}
