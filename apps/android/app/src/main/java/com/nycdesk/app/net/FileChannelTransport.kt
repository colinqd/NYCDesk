package com.nycdesk.app.net

import android.util.Log
import com.nycdesk.app.protocol.FileChannelMsg
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.Json
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets
import java.security.GeneralSecurityException
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket

private const val TAG = "NYCD-FileChannel"

/**
 * 独立文件通道（schema_rev 33）的客户端传输：**第二条 TCP 连接**，文件字节不再走画面那条。
 *
 * 为什么要有它（用户三条硬要求：不依靠远程画面的通道 / 双向 / 断链续传 / 实时状态）：
 * rev 21 把 `file_offer/chunk/done` 塞进会话通道，与视频、输入共用一条 TCP 和同一个发送
 * 队列。传大文件时那条队列就是画面卡顿的来源；反过来画面重连会把一次传输打断在中间。
 * 独立连接把两件事彻底解耦。
 *
 * 与 [SessionFileTransport] 的关系：两者实现同一个 [FileTransport]，上层
 * [FileTransferController] 一行都不用改 —— 这正是当初把它抽成接口的理由。
 *
 * 线程模型：
 *   * 一条**读线程**：解帧 → 分派（文件族给 [onInbound]，任务状态给 [onTaskStatus]）；
 *   * 一条**写线程**：从有界队列取帧写出去。队列满时 [sendBulk] 返回 false，调用方下一拍
 *     重试 —— **绝不阻塞**调用方，因为调用方是控制器那条按时拍推进的线程。
 *
 * 令牌口径：一次性 + 30s 时效。令牌过期（用户先做了别的事）时被控端回
 * `file_channel_ready(ok=false, error_code=FILE_CHANNEL_TOKEN_EXPIRED)` 并断链，本类
 * 如实失败并回调 [onClosed] —— 上层据此退回会话内文件族，而不是让用户对着一条永远
 * 连不上的通道等。
 */
class FileChannelTransport(
    private val config: Config,
    private val callbacks: Callbacks = Callbacks(),
) : FileTransport {

    /**
     * 拨号参数。收成一个对象而不是九个构造参数：九个参数里任意两个相邻的 String
     * （host / token / pin）传反了编译器一句话都不说，而表现是"文件通道连不上"。
     *
     * [pinHex] 必须非空：文件通道协议上只有一次性令牌，**没有任何宿主身份证明**（见
     * [TlsDial] 的说明）。空 pin 的会话（[SessionTransport.Mode.TlsUnpinned]）在选路时就被
     * [pinnedFileChannelPin] 拦下、退回会话内文件族；这里再用构造期检查兜底，让"没 pin 的
     * 文件通道"在类型上就建不出来。
     */
    data class Config(
        val host: String,
        val port: Int,
        val token: String,
        val pinHex: String,
        val timeoutMs: Int = 6_000,
    ) {
        init {
            require(pinHex.isNotBlank()) { "文件通道需要钉住宿主证书的 pin，空 pin 会话不拨这条通道" }
        }
    }

    /** 三条出口。默认全空 = 只连不通知（诊断用）。 */
    data class Callbacks(
        val onInbound: (FileInbound) -> Unit = {},
        val onTaskStatus: (FileChannelMsg.TaskStatus) -> Unit = {},
        val onClosed: (String) -> Unit = {},
    )

    private val running = AtomicBoolean(false)
    private val outbound = ArrayBlockingQueue<ByteArray>(QUEUE_FRAMES)

    @Volatile private var socket: Socket? = null
    @Volatile private var output: OutputStream? = null
    @Volatile private var linkBytesPerSecond: Long = 0

    /** 本端主动 close() 过：握手失败后不许再换 1.2 重试（否则 close 打断不了拨号）。 */
    @Volatile private var cancelled: Boolean = false

    @Volatile private var reader: Thread? = null
    @Volatile private var writer: Thread? = null

    /** 握手成功、可以开始收发。false 时上层必须继续用会话内文件族。 */
    @Volatile var ready: Boolean = false
        private set

    /** 连不上/令牌被拒的原因（人类可读，不含令牌）。 */
    @Volatile var failure: String = ""
        private set

    /**
     * 协商到的 TLS 版本（明文联调模式为空串）。
     *
     * 为什么值得单独暴露：被控端优先 TLS 1.3、对端只支持 1.2 时回退 1.2，而「连上了」
     * 不等于「协商到 1.3」—— 版本号能如实说出来。与会话通道的
     * [SessionClient.negotiatedProtocol] 同一条口径。
     */
    @Volatile var negotiatedProtocol: String = ""
        private set

    /**
     * 拨号 + hello + 等 ready。**阻塞**，必须在自己的线程上调用（拨号会等 TCP 与 TLS）。
     *
     * 返回 true = 通道可用；false = 原因在 [failure]，调用方退回会话内文件族。
     */
    fun connect(): Boolean {
        if (running.get()) return ready
        cancelled = false
        failure = ""
        Log.i(TAG, "dial host=${config.host} port=${config.port} timeout_ms=${config.timeoutMs}")
        // 统一 deadline：TCP connect、TLS 握手、等 file_channel_ready 共用一份预算。
        // 旧实现只给 connect 设了超时，宿主接受 TCP 后不说话时 startHandshake / 读 ready
        // 会永久阻塞，界面停在连接中且取消不了（F-04）。
        val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(config.timeoutMs.toLong())
        try {
            val stream = TlsDial.dial(config, deadline, { cancelled }, { socket = it })
            negotiatedProtocol = (stream as? SSLSocket)?.session?.protocol ?: ""
            Log.i(TAG, "tls=${negotiatedProtocol.ifEmpty { "plaintext" }}")
            socket = stream
            stream.soTimeout = remainingMs(deadline)
            output = BufferedOutputStream(stream.getOutputStream(), 64 * 1024)
            val input = BufferedInputStream(stream.getInputStream(), 64 * 1024)
            running.set(true)

            // hello 必须是这条连接上的第一条消息：被控端在收到它之前不解析任何东西。
            FrameIo.write(
                output ?: throw IOException("file channel not connected"),
                FileChannelMsg.hello(config.token).toByteArray(StandardCharsets.UTF_8),
                this,
            )
            val first = FrameIo.read(input) ?: run {
                failure = "file channel closed before ready"
                closeQuietly()
                return false
            }
            val body = FrameIo.parseObject(first) ?: run {
                failure = "file channel sent a non-object first frame"
                closeQuietly()
                return false
            }
            if (FileChannelMsg.classify(body) != FileChannelMsg.FILE_CHANNEL_READY) {
                failure = "file channel did not answer with file_channel_ready"
                closeQuietly()
                return false
            }
            val answer = FileChannelMsg.parseReady(body) ?: run {
                failure = "malformed file_channel_ready"
                closeQuietly()
                return false
            }
            if (!answer.ok) {
                // 三种失败对主控端的动作不同，但都只有一条路：退回会话内文件族。
                failure = answer.errorCode.ifEmpty { "FILE_CHANNEL_REFUSED" } +
                    (if (answer.message.isEmpty()) "" else ": ${answer.message}")
                closeQuietly()
                return false
            }
            // 就绪之后是长连接：读线程靠对端心跳与 EOF 判活，不设读超时。
            stream.soTimeout = 0
            ready = true
            Log.i(TAG, "ready max_tasks=${answer.maxTasks} max_bytes=${answer.maxBytes}")
            startWriter()
            startReader(input)
            return true
        } catch (_: SocketTimeoutException) {
            failure = "file channel timed out after ${config.timeoutMs}ms"
            Log.i(TAG, "dial failed timeout=${failure}")
            closeQuietly()
            return false
        } catch (e: IOException) {
            failure = e.message ?: "io error"
            Log.i(TAG, "dial failed io=${failure}")
            closeQuietly()
            return false
        } catch (e: java.security.GeneralSecurityException) {
            failure = e.message ?: "tls error"
            Log.i(TAG, "dial failed tls=${failure}")
            closeQuietly()
            return false
        }
    }

    private fun startWriter() {
        val thread = Thread({
            var lastWrite = System.currentTimeMillis()
            try {
                while (running.get()) {
                    val frame = outbound.poll(200, TimeUnit.MILLISECONDS)
                    val now = System.currentTimeMillis()
                    // 队列空且离上次写超过一拍 = 该发心跳了。传输层心跳是**空帧**：
                    // 被控端按收到的任意字节刷新存活判定，`heartbeat_ms × heartbeat_miss`
                    // （3s × 3）内一个字节都没有就判死。不发心跳的文件通道活不过 9 秒 ——
                    // 与会话通道同一条契约（`SessionClient.startHeartbeat`，2s 一拍）。
                    val payload = when {
                        frame != null -> frame
                        now - lastWrite >= HEARTBEAT_MS -> EMPTY_FRAME
                        else -> continue
                    }
                    FrameIo.write(
                        output ?: throw IOException("file channel not connected"), payload, this,
                    )
                    lastWrite = now
                }
            } catch (e: IOException) {
                // 写失败 = 链路断了。关掉 socket 让读线程也退出并回调 onClosed（否则读线程
                // 可能还卡在 read 上，上层永远等不到「退回会话通道」）。
                Log.i(TAG, "writer exit io=${e.message}")
                running.set(false)
                closeQuietly()
            }
        }, "nycdesk-file-channel-writer")
        thread.isDaemon = true
        writer = thread
        thread.start()
    }

    private fun startReader(input: InputStream) {
        val thread = Thread({
            var reason = "file channel closed"
            var frames = 0
            try {
                while (running.get()) {
                    val frame = FrameIo.read(input) ?: break
                    // 空帧 = 传输层心跳，不下交（与 native 的 `channel.cpp` 同一条判据）。
                    if (frame.isEmpty()) continue
                    frames += 1
                    if (frames == 1) {
                        Log.i(TAG, "reader first frame bytes=${frame.size}")
                    }
                    dispatch(frame)
                }
            } catch (e: IOException) {
                reason = e.message ?: "io error"
            } catch (
                @Suppress("TooGenericExceptionCaught")
                e: RuntimeException,
            ) {
                // 要的就是"任何运行时异常"：目的是把类型记进 reason 再原样抛出，不是处理它。
                // 分派里抛运行时异常时，finally 会照样收尾并把通道关掉 —— 而默认的
                // reason 是 "file channel closed"，看起来像对端关的。把类型记下来再抛。
                reason = "runtime ${e.javaClass.simpleName}: ${e.message}"
                throw e
            } finally {
                val wasReady = ready
                ready = false
                running.set(false)
                closeQuietly()
                Log.i(TAG, "reader exit reason=$reason frames=$frames was_ready=$wasReady")
                if (wasReady) callbacks.onClosed(reason)
            }
        }, "nycdesk-file-channel-reader")
        thread.isDaemon = true
        reader = thread
        thread.start()
    }

    private fun dispatch(frame: ByteArray) {
        val body = FrameIo.parseObject(frame) ?: return
        when (FileChannelMsg.classify(body)) {
            FileChannelMsg.FILE_TASK_STATUS -> {
                FileChannelMsg.parseTaskStatus(body)?.let(callbacks.onTaskStatus)
            }
            // 对端要求暂停/继续：只有发送端能真的停下，接收端忽略（与 native 同一条判据）。
            FileChannelMsg.FILE_TASK_CONTROL -> Unit
            else -> {
                // 文件族（offer/accept/reject/chunk/done/cancel）与 file_resume 都交给
                // 既有状态机 —— 它们在这条连接上的语义与会话通道上完全一样。
                val text = String(frame, StandardCharsets.UTF_8)
                FileMsg.parse(text)?.let(callbacks.onInbound)
            }
        }
    }

    // ---- FileTransport ----

    override fun sendControl(json: String): Boolean {
        if (!ready) return false
        return outbound.offer(json.toByteArray(StandardCharsets.UTF_8))
    }

    override fun sendBulk(json: String): Boolean {
        if (!ready) return false
        // 队列满 = 发送口跟不上，调用方下一拍重试（与 SessionFileTransport 同一口径）。
        return outbound.offer(json.toByteArray(StandardCharsets.UTF_8))
    }

    /**
     * 独立连接上**没有**输入帧要抢路：这正是这条通道存在的理由。
     * 恒为 false，让发送端不必为画面让路。
     */
    override fun inputPending(): Boolean = false

    override fun linkBytesPerSecond(): Long = linkBytesPerSecond

    fun close() {
        Log.i(TAG, "close() called")
        cancelled = true
        running.set(false)
        ready = false
        closeQuietly()
    }

    private fun closeQuietly() {
        running.set(false)
        try { socket?.close() } catch (_: Exception) { }
        socket = null
        output = null
    }

    private companion object {
        /** 与 native 的发送队列同一量级：够吸收一次突发，又不至于把内存吃光。 */
        const val QUEUE_FRAMES = 64

        /** 传输层心跳周期：与会话通道同值（`SessionClient.startHeartbeat` 的 2s）。 */
        const val HEARTBEAT_MS = 2_000L

        /** 零长载荷 = 传输层心跳。 */
        val EMPTY_FRAME = ByteArray(0)
    }
}

/** 距离统一 deadline 还剩多少毫秒；已经用完就按超时失败，不把 0 传给 soTimeout（0 = 无限）。 */
private fun remainingMs(deadlineNanos: Long): Int {
    val remaining = TimeUnit.NANOSECONDS.toMillis(deadlineNanos - System.nanoTime())
    if (remaining <= 0L) throw SocketTimeoutException("file channel handshake timed out")
    return remaining.coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
}

/**
 * `[u32 LE 长度][payload]` 帧的读写（与 native `transport/framing.hpp` 同一口径）。
 *
 * 为什么单独一个对象：这套编解码在会话通道、信令、文件通道上各有一份，而"长度前缀
 * 用大端还是小端"这种错法在两端都自洽时完全看不出来 —— 只有真连一次才知道。
 * 抽出来之后至少文件通道这一份与会话那一份是同一套字节序。
 */
private object FrameIo {
    /** 单帧上限：与 native `max_message_bytes` 同一条口径。 */
    const val MAX_FRAME_BYTES = 8 * 1024 * 1024

    fun write(stream: OutputStream, payload: ByteArray, lock: Any) {
        val header = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(payload.size).array()
        synchronized(lock) {
            stream.write(header)
            stream.write(payload)
            stream.flush()
        }
    }

    fun read(input: InputStream): ByteArray? {
        val header = ByteArray(4)
        if (!readFully(input, header)) return null
        val size = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN).int
        if (size < 0 || size > MAX_FRAME_BYTES) {
            throw IOException("file channel frame size out of range: $size")
        }
        // 零长载荷是**传输层心跳**，不是错误：native 侧对空帧只 `++heartbeats_received`、
        // 不下交（`channel.cpp` 的 "空帧 = 传输层心跳"）。把它当协议错误处理，被控端
        // 第一拍心跳（3s）就会把这条通道判死 —— 2026-12-22 真机实测正是如此：
        // `reader exit reason=file channel frame size out of range: 0`。
        if (size == 0) return ByteArray(0)
        val payload = ByteArray(size)
        if (!readFully(input, payload)) return null
        return payload
    }

    fun parseObject(frame: ByteArray): Map<*, *>? = try {
        Json.parse(String(frame, StandardCharsets.UTF_8)) as? Map<*, *>
    } catch (_: RuntimeException) {
        null
    }

    private fun readFully(input: InputStream, buffer: ByteArray): Boolean {
        var offset = 0
        while (offset < buffer.size) {
            val read = input.read(buffer, offset, buffer.size - offset)
            if (read < 0) {
                if (offset == 0) return false
                throw EOFException("file channel truncated frame")
            }
            offset += read
        }
        return true
    }
}

/**
 * 文件通道的 TLS 包装：**只接受 pin 钉住的宿主证书**。
 *
 * 为什么这里没有「没 pin 交给 SRP / 明文」两条路：会话通道在 [SessionTransport.Mode.TlsUnpinned]
 * 下靠 SRP-6a 认宿主，但文件通道协议只有一次性令牌（`file_channel_hello` / `file_channel_ready`
 * 没有任何宿主身份证明）。空 pin 的 TLS 只加密不认证 —— 接受任意证书等于允许主动 MITM 终结
 * 加密后转发令牌。所以未钉住宿主的会话不拨这条连接，退回已被 SRP 认证的会话内文件族：
 * 选路由 [pinnedFileChannelPin] 把关，[FileChannelTransport.Config] 的构造期再兜底要求 pin 非空。
 *
 * 版本口径与会话通道一致（NYCD-441）：先只开 TLS 1.3，对端只支持 1.2 时换新 TCP 重试一次；
 * 两条路径共用同一个 pin TrustManager，校验强度相同。
 */
private object TlsDial {
    /**
     * 拨号 + TLS：先只开 1.3；对端只支持 1.2（Win10 1809 宿主）时换一条新 TCP 用 1.2 重试一次。
     * 身份类失败与超时不重试（见 [TlsProtocolPolicy]）。
     */
    fun dial(
        config: FileChannelTransport.Config,
        deadline: Long,
        isCancelled: () -> Boolean,
        onRaw: (Socket) -> Unit,
    ): Socket {
        var lastError: Exception? = null
        for (legacy in listOf(false, true)) {
            if (isCancelled()) throw IOException("file channel closed")
            val raw = Socket()
            raw.tcpNoDelay = true
            // 握手前就把 raw 存进可 close 字段：close() 才能打断还在握手的连接。
            onRaw(raw)
            try {
                raw.connect(InetSocketAddress(config.host, config.port), remainingMs(deadline))
                raw.soTimeout = remainingMs(deadline)
                return wrap(raw, config, remainingMs(deadline), legacy)
            } catch (e: IOException) {
                runCatching { raw.close() }
                lastError = e
                if (isCancelled() || legacy || !TlsProtocolPolicy.shouldRetryWithTls12(e)) throw e
                Log.w(TAG, "tls_fallback=1.2 stage=file_channel reason=${e.javaClass.simpleName}: ${e.message}")
            } catch (e: GeneralSecurityException) {
                runCatching { raw.close() }
                lastError = e
                if (isCancelled() || legacy || !TlsProtocolPolicy.shouldRetryWithTls12(e)) throw e
                Log.w(TAG, "tls_fallback=1.2 stage=file_channel reason=${e.javaClass.simpleName}: ${e.message}")
            }
        }
        throw lastError ?: IOException("file channel tls failed")
    }

    fun wrap(raw: Socket, config: FileChannelTransport.Config, soTimeoutMs: Int, legacy: Boolean): Socket {
        val trust = TlsPin.pinOnlyTrustManagers(config.pinHex)
        val context = SSLContext.getInstance("TLS").apply { init(null, trust, null) }
        val ssl = context.socketFactory.createSocket(raw, config.host, config.port, true) as SSLSocket
        try {
            // 握手前就在 SSLSocket 上设读超时：只设 raw 的 soTimeout 不保证被包装后的
            // SSLSocket 继承（F-04：宿主接受 TCP 后不说话时握手会永久阻塞）。
            ssl.soTimeout = soTimeoutMs
            TlsProtocolPolicy.applyProtocols(ssl, legacy)
            ssl.startHandshake()
            val negotiated = ssl.session.protocol
            if (!TlsProtocolPolicy.verifyNegotiated(legacy, negotiated)) {
                throw TlsProtocolPolicy.TlsVersionMismatchException(
                    TlsProtocolPolicy.expectedProtocol(legacy),
                    negotiated,
                )
            }
            return ssl
        } catch (e: IOException) {
            try { ssl.close() } catch (_: IOException) { }
            try { raw.close() } catch (_: IOException) { }
            throw e
        }
    }
}

/**
 * 文件通道选路：只有宿主证书被 pin 钉住的会话才允许拨这条连接，返回归一化后的 pin。
 *
 * 空 pin（[SessionTransport.Mode.TlsUnpinned]，身份只由配对码 SRP 认）或格式非法的 pin
 * 一律返回 null —— 调用方（MainActivity）据此禁用独立文件通道、退回已被 SRP 认证的
 * 会话内文件族。为什么不在空 pin 下走 `tofuTrustManagers`：那等于接受任意证书，
 * 而这条通道协议上只有一次性令牌、没有宿主身份证明，主动 MITM 就能拿走令牌。
 */
internal fun pinnedFileChannelPin(pinHex: String?): String? = try {
    val trimmed = pinHex?.trim().orEmpty()
    if (trimmed.isEmpty()) null else TlsPin.normalizePin(trimmed)
} catch (_: IllegalArgumentException) {
    null
}
