package com.nycdesk.app.net.host

import com.nycdesk.app.media.MediaHeader
import com.nycdesk.app.net.ClipboardBackend
import com.nycdesk.app.net.ClipboardChannel
import com.nycdesk.app.net.FrameReader
import com.nycdesk.app.net.Framing
import com.nycdesk.app.protocol.AudioMsg
import com.nycdesk.app.protocol.Base64
import com.nycdesk.app.protocol.ClipboardMsg
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import java.io.EOFException
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets
import java.util.ArrayDeque
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Semaphore
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import javax.net.ssl.SSLSocket

/** 被控会话的启动/握手失败。消息直接给用户看，调用方不许吞掉换成"连接失败"。 */
class HostSessionException(message: String, cause: Throwable? = null) : Exception(message, cause)

/**
 * Android 作为**被控端**接受一条会话。
 *
 * 一条连接的顺序（与 native `RunHostHandshake` 逐拍一致）：
 *
 * ```
 * 主控端                           被控端（本类）
 *   │ ── TCP/TLS 1.3 握手 ─────────► │  自签证书（Keystore），主控端 pin / SRP 认身份
 *   │ ── HELLO {srp_client_A,       │
 *   │          srp_nonce, ...} ────► │  校验 A 长度/范围、nonce 非零且未重放
 *   │ ◄── AUTH_CHALLENGE {salt,     │
 *   │       server_B, nonce, ...} ── │
 *   │ ── AUTH_RESPONSE {proof,      │
 *   │       srp_nonce 回显} ───────► │  验 M1；失败回 ERROR AUTH_FAILED 并断开
 *   │ ◄── START {role=Host,         │
 *   │       proof_m2, displays} ──── │  以后：camera_list / audio_list 各一条
 *   │ ◄── 媒体包（20B 头 + Annex-B）│  每编出一帧就发（有界队列，满了丢非关键帧）
 *   │ ── session.input / text ─────► │  → InputSink
 *   │ ── session.bye ──────────────► │  释放注入，回到等待
 * ```
 *
 * 生命周期：`start()` 绑定端口并开始 accept；`stop()` 关闭端口、断开当前连接、释放注入。
 * 一个实例只跑一次（UI 每次启动都新建一个），这样"断开后端口不可达"是一条可以直接断言的
 * 事实，而不是"某种情况下可能还开着"。
 *
 * 单会话：accept 循环在**当前会话结束前不会接受下一条连接**。与桌面宿主一致
 * （一次只服务一个主控端），也避免两条会话同时往一个 InputSink 注入。
 */
class HostSession(
    val config: Config,
    private val identity: HostIdentity,
    private val frames: FrameSource,
    private val input: InputSink,
    private val listener: Listener,
    private val clipboardBackend: ClipboardBackend? = null,
) {

    /**
     * @param port 0 = 系统分配（测试）；UI 传用户端口。
     * @param pairCode 配对码（任意大小写/连字符形式，内部规范化）。**必填**。
     * @param displayWidth/Height/Density 用于 START 的屏表与期望尺寸（这台手机自己的屏）。
     */
    data class Config(
        val port: Int,
        val pairCode: String,
        val allowCamera: Boolean = false,
        val allowMicrophone: Boolean = false,
        /**
         * 采集端**真的能出**这一路吗（能力位，不是授权位）。
         *
         * **本版未交付**：被控端麦克风/摄像头链路没有接线（`AndroidFrameSource.updateGrants`
         * 无调用方、`audioSink` 无赋值，`AudioCapture`/`MediaGrantGate` 只有单测驱动），
         * 所以 `MainActivity` 传进来的 `CAMERA_SUPPORTED`/`AUDIO_SUPPORTED` 恒 false。
         * 列表里的 `allowed` 必须是「用户允许 && 本端做得到」，否则主控端会按能力去请求，
         * 然后一直等一张永远不会来的帧；不要为了「看起来支持」把能力位改成 true。
         */
        val cameraSupported: Boolean = false,
        val audioSupported: Boolean = false,
        val displayWidth: Int = 1080,
        val displayHeight: Int = 2400,
        val displayDensity: Float = 3f,
        val handshakeTimeoutMs: Int = 10_000,
        val frameQueueCapacity: Int = 8,
    ) {
        init {
            require(port in 0..65535) { "端口必须在 0..65535：$port" }
            require(handshakeTimeoutMs > 0) { "握手超时必须为正" }
            require(frameQueueCapacity in 1..1024) { "帧队列容量必须在 1..1024" }
            require(displayWidth > 0 && displayHeight > 0) { "屏幕尺寸必须为正" }
        }

        /** 规范形式；非法/为空时由 [HostSession] 构造器拒绝。 */
        val normalizedPairCode: String get() = HostSrp.normalize(pairCode)
    }

    interface Listener {
        /** 端口已绑定（握手前就可以把端口/指纹显示给用户）。 */
        fun onListening(port: Int, fingerprintHex: String)

        /** 一条连接完成 SRP 握手，进入被控中。 */
        fun onClientConnected(deviceLabel: String, platform: String)

        /** 已建立的会话结束（对端断开、发送失败、本端停止）。 */
        fun onClientClosed(reason: String)

        /** 一条连接没走到会话就被拒（配对码错、协议不符、握手超时）。监听仍在继续。 */
        fun onClientRejected(reason: String)
    }

    private val normalizedCode = config.normalizedPairCode
    private val dispatcher = HostInputDispatcher(input)
    private val replay = HostReplayWindow()
    private val frameIds = AtomicLong(0)

    @Volatile private var running = false
    @Volatile private var boundPort = 0
    @Volatile private var clientSocket: SSLSocket? = null
    @Volatile private var sessionOpen = false
    @Volatile private var sessionFailure: String? = null
    @Volatile private var activeQueue: HostFrameQueue? = null

    private var serverSocket: javax.net.ssl.SSLServerSocket? = null
    private var acceptThread: Thread? = null

    /** 单会话槽：认证通过后才占，占不到说明已有主控端在会话中（F-09 并发 accept 后必须显式守）。 */
    private val sessionSlot = AtomicBoolean(false)

    /** 同时在握手/会话的连接上限：未认证连接不能无限开线程把内存吃光。 */
    private val pendingHandshakes = Semaphore(MAX_PENDING_HANDSHAKES)

    /** 已 accept、尚未收尾的连接（含在途握手）：stop() 要能把它们全部关掉。 */
    private val pendingSockets: MutableSet<SSLSocket> = ConcurrentHashMap.newKeySet()

    /**
     * 因注入后端**不可用**而被拒的输入条数（无障碍服务没开等）。
     *
     * 与"实现抛异常"分开：那是注入代码坏了，这是"本端根本没人能注入"。混在一起会让
     * 「服务没开」看起来像「注入代码坏了」，处置完全不同。
     */
    var inputRejected: Long = 0L
        private set

    val boundPortOrZero: Int get() = boundPort
    val isRunning: Boolean get() = running

    init {
        if (normalizedCode.isEmpty()) {
            throw HostSessionException(
                if (config.pairCode.isBlank()) HostTexts.PAIR_CODE_REQUIRED
                else "配对码格式不对：${config.pairCode}（需要 6 或 8 位 A-Z/0-9）",
            )
        }
    }

    /**
     * 绑定端口并开始接受连接。**同步绑定**：返回后端口要么已经在监听，要么抛
     * [HostSessionException]（端口占用、TLS 1.3 不可用），不留"稍后才知道失败"的中间态。
     */
    fun start() {
        check(!running) { "HostSession 只能启动一次" }
        val socket = HostTls.createServerSocket(identity, config.port)
        socket.soTimeout = ACCEPT_POLL_MS
        serverSocket = socket
        boundPort = socket.localPort
        running = true
        listener.onListening(boundPort, identity.fingerprintHex)
        acceptThread = Thread({ acceptLoop(socket) }, "nycdesk-host-accept").apply {
            isDaemon = true
            start()
        }
    }

    /**
     * 释放一切：停止监听、断开当前连接、释放按下的键。
     *
     * 幂等。返回时端口已经关闭（accept 线程已退出），测试可以立刻断言不可达。
     */
    fun stop() {
        running = false
        runCatching { serverSocket?.close() }
        serverSocket = null
        // 在途握手的连接不在 clientSocket 里：逐个关掉，否则 stop() 后它们还会卡到握手超时。
        pendingSockets.toList().forEach { runCatching { it.close() } }
        closeClient()
        val accept = acceptThread
        acceptThread = null
        if (accept != null && accept !== Thread.currentThread()) {
            accept.join(ACCEPT_JOIN_MS)
        }
        runCatching { frames.stop() }
        runCatching { input.releaseAll() }
        runCatching { clipboardBackend?.close() }
    }

    /** 主控端要求降规格时转发给采集端；本层不缓存、不假装生效。 */
    fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int) {
        runCatching { frames.updateQuality(maxWidth, fps, bitrateKbps) }
    }

    private fun acceptLoop(socket: javax.net.ssl.SSLServerSocket) {
        while (running) {
            val client = try {
                socket.accept() as SSLSocket
            } catch (_: SocketTimeoutException) {
                continue
            } catch (_: Exception) {
                break
            }
            // 握手与会话都不许占住 accept 线程：未认证连接只要连上不发 ClientHello 就能把
            // 唯一线程按 handshakeTimeoutMs 卡住，后续合法主控端全被堵在 backlog 外（F-09）。
            if (!pendingHandshakes.tryAcquire()) {
                runCatching { client.close() }
                listener.onClientRejected("同时握手的连接过多，已拒绝")
                continue
            }
            pendingSockets += client
            Thread({
                try {
                    serve(client)
                } finally {
                    pendingSockets -= client
                    pendingHandshakes.release()
                }
            }, "nycdesk-host-session").apply {
                isDaemon = true
                start()
            }
        }
    }

    private fun createClipboard(wire: Wire): ClipboardChannel {
        var channelRef: ClipboardChannel? = null
        val clipboard = ClipboardChannel(
            backend = clipboardBackend,
            onSend = { message -> wire.sendRawJson(message) },
            onAssembled = { data ->
                val applied = channelRef?.applyLocal(data) == true
                android.util.Log.i(
                    "nycdesk",
                    "clipboard_apply format=${data.format.wire} ok=${if (applied) 1 else 0}",
                )
            },
        )
        channelRef = clipboard
        // 剪贴板默认开启（用户 2026-12-27）：不设启用闸门，协议侧只保留观测日志。
        android.util.Log.i("nycdesk", "clipboard_authorization=granted")
        android.util.Log.i(
            "nycdesk",
            "clipboard=enabled backend=${if (clipboardBackend != null) "native" else "none"}",
        )
        return clipboard
    }

    private fun serve(client: SSLSocket) {
        var claimed = false
        var connected = false
        var reason = "连接已关闭"
        var writer: Thread? = null
        var queue: HostFrameQueue? = null
        var clipboardChannel: ClipboardChannel? = null

        try {
            HostTls.handshake(client, config.handshakeTimeoutMs)
            val wire = Wire(client)
            val hello = handshake(wire)
            // 单会话：认证通过后才占会话槽；占不到说明已有主控端在会话中，明确拒绝而不是
            // 让第二条会话并发写同一套 frames/input。
            if (!sessionSlot.compareAndSet(false, true)) {
                sendError(wire, "SESSION_BUSY", "已有主控端在会话中", fatal = true)
                throw Rejected("已有主控端在会话中：拒绝第二条会话")
            }
            claimed = true
            clientSocket = client
            sessionOpen = true
            sessionFailure = null
            val q = HostFrameQueue(config.frameQueueCapacity)
            queue = q
            activeQueue = q
            sendStart(wire, hello)
            connected = true
            listener.onClientConnected(
                deviceLabel = hello.deviceName.ifBlank { hello.deviceId.ifBlank { "一台设备" } },
                platform = hello.platform,
            )
            val clipboard = createClipboard(wire)
            clipboardChannel = clipboard
            writer = startWriter(wire, q)
            frames.start(
                { frame -> if (sessionOpen) q.offer(frame) },
                { message ->
                    sessionFailure = message.ifBlank { "采集端报告了未知错误" }
                    closeClient()
                },
            )
            readLoop(wire, clipboard)
            reason = sessionFailure ?: "对端断开了会话"
        } catch (e: Rejected) {
            reason = e.message ?: "连接被拒绝"
            if (connected) sessionFailure = null
        } catch (e: Exception) {
            // 采集端报错时关闭 socket 会让读循环抛 SocketException：原因必须用采集端那一句，
            // 而不是让"Socket closed"盖掉"屏幕录制被撤销"——后者才是用户能处置的事实。
            reason = if (claimed) {
                sessionFailure ?: if (running) {
                    "会话异常：${e.javaClass.simpleName} ${e.message.orEmpty()}".trim()
                } else {
                    "会话已断开"
                }
            } else {
                "握手失败：${e.javaClass.simpleName} ${e.message.orEmpty()}".trim()
            }
        } finally {
            runCatching { clipboardChannel?.close() }
            if (claimed) {
                cleanupSession(queue, writer)
            } else {
                runCatching { client.close() }
            }
            android.util.Log.w(
                "nycdesk",
                if (connected) "host.session.closed reason=$reason" else "host.session.rejected reason=$reason",
            )
            if (connected) listener.onClientClosed(reason) else listener.onClientRejected(reason)
        }
    }

    /**
     * 已占会话槽的那条会话收尾：停采集/释放注入/关 socket/放会话槽。
     *
     * 会话槽释放放在 finally：收尾里任何一步抛异常都不能把它留在占用态 —— 那会让之后
     * 所有主控端永远收到 SESSION_BUSY，只能重启被控端。
     */
    private fun cleanupSession(queue: HostFrameQueue?, writer: Thread?) {
        try {
            sessionOpen = false
            runCatching { frames.stop() }
            runCatching { input.releaseAll() }
            queue?.close()
            runCatching { clientSocket?.close() }
            clientSocket = null
            activeQueue = null
            if (writer != null && writer !== Thread.currentThread()) writer.join(WRITER_JOIN_MS)
            runCatching { frames.stop() }
            input.releaseAll()
        } finally {
            sessionSlot.set(false)
        }
    }

    // ---------------- 握手 ----------------

    private data class Hello(
        val deviceId: String,
        val deviceName: String,
        val platform: String,
        val proofM2: ByteArray,
    )

    private fun handshake(wire: Wire): Hello {
        val deadline = System.currentTimeMillis() + config.handshakeTimeoutMs
        val first = wire.read(remaining(deadline))
            ?: throw Rejected("握手超时：对端没有在 ${config.handshakeTimeoutMs / 1000} 秒内发送 hello")
        val hello = try {
            Json.parse(String(first, StandardCharsets.UTF_8)) as? Map<*, *>
                ?: throw Rejected("hello 不是 JSON 对象")
        } catch (e: Rejected) {
            throw e
        } catch (e: RuntimeException) {
            throw Rejected("hello 解析失败：${e.message}")
        }

        val version = hello.long("version") ?: 0L
        if (version > PROTOCOL_VERSION) {
            sendError(wire, "VERSION_UNSUPPORTED", "本端只支持会话协议版本 $PROTOCOL_VERSION", fatal = true)
            throw Rejected("对端协议版本 $version 高于本端支持的 $PROTOCOL_VERSION")
        }

        // 配对码必填：没有 A/nonce 的 hello 不是"跳过认证"，而是"用了一个本端不接受的身份"。
        val aWire = hello.str("srp_client_A")
        if (aWire == null) {
            sendError(wire, "AUTH_FAILED", "本机要求配对码认证（hello.srp_client_A 缺失）", fatal = true)
            throw Rejected("对端没有提供配对码认证：本机必须用配对码，不接受未认证连接")
        }
        val clientA = try {
            Base64.decode(aWire)
        } catch (e: RuntimeException) {
            throw Rejected("srp_client_A 不是合法 base64")
        }
        if (clientA.size != SRP_MODULUS_BYTES) {
            throw Rejected("srp_client_A 长度 ${clientA.size}，应为 $SRP_MODULUS_BYTES 字节")
        }
        val nonceWire = hello.str("srp_nonce")
            ?: throw Rejected("hello 缺少 srp_nonce（拒绝无法防重放的握手）")
        val nonce = try {
            Base64.decode(nonceWire)
        } catch (e: RuntimeException) {
            throw Rejected("srp_nonce 不是合法 base64")
        }
        if (nonce.size != 8) throw Rejected("srp_nonce 长度 ${nonce.size}，应为 8 字节")
        val nonceValue = nonce.fold(0L) { acc, byte -> (acc shl 8) or (byte.toLong() and 0xFF) }
        if (nonceValue == 0L) throw Rejected("srp_nonce 全零：按协议必须拒绝")
        if (!replay.accept(nonceValue)) throw Rejected("srp_nonce 重放：这次握手不再继续")

        val srp = HostSrp(normalizedCode)
        val challenge = srp.start()
        val challengeNonce = ByteArray(8).also { java.security.SecureRandom().nextBytes(it) }
        wire.sendJson(
            Json.obj(
                "method" to HostSrp.METHOD,
                "salt" to Base64.encode(challenge.salt),
                "iterations" to 0,
                "nonce" to Base64.encode(challengeNonce),
                "server_B" to Base64.encode(challenge.serverB),
                "group" to HostSrp.GROUP,
            ),
        )

        val responseFrame = wire.read(remaining(deadline))
            ?: throw Rejected("握手超时：对端没有回 auth_response")
        val response = try {
            Json.parse(String(responseFrame, StandardCharsets.UTF_8)) as? Map<*, *>
                ?: throw Rejected("auth_response 不是 JSON 对象")
        } catch (e: Rejected) {
            throw e
        } catch (e: RuntimeException) {
            throw Rejected("auth_response 解析失败：${e.message}")
        }
        val echoedNonce = response.str("srp_nonce")?.let {
            runCatching { Base64.decode(it) }.getOrNull()
        } ?: throw Rejected("auth_response 缺少 srp_nonce 回显")
        if (!echoedNonce.contentEquals(nonce)) {
            throw Rejected("auth_response 的 srp_nonce 与 hello 不一致（拒绝拼接重放）")
        }
        val proof = response.str("proof")?.let {
            runCatching { Base64.decode(it) }.getOrNull()
        } ?: throw Rejected("auth_response 缺少 proof")
        val result = srp.verify(clientA, proof)
        if (!result.authenticated) {
            sendError(wire, "AUTH_FAILED", "配对码不匹配", fatal = true)
            throw Rejected("配对码不匹配：已拒绝这次连接，监听仍在继续")
        }
        return Hello(
            deviceId = hello.str("device_id").orEmpty(),
            deviceName = hello.str("device_name").orEmpty(),
            platform = hello.str("platform").orEmpty(),
            proofM2 = result.proofM2,
        )
    }

    /** 认证通过之后才发 START 与媒体能力表：会话槽占不到时一条都不许发。 */
    private fun sendStart(wire: Wire, hello: Hello) {
        wire.sendJson(
            Json.obj(
                "session_id" to "android-" + java.lang.Long.toHexString(System.currentTimeMillis()),
                "role" to "Host",
                "roles" to listOf("host", "client"),
                "active_direction" to "client_to_host",
                "coord_space" to "absolute_norm",
                "profile" to "Office",
                "display_id" to 0,
                "width" to config.displayWidth,
                "height" to config.displayHeight,
                "cursor_baked" to false,
                "displays" to listOf(
                    Json.obj(
                        "id" to 1,
                        "x" to 0,
                        "y" to 0,
                        "width" to config.displayWidth,
                        "height" to config.displayHeight,
                        "scale" to config.displayDensity,
                    ),
                ),
                "proof_m2" to Base64.encode(hello.proofM2),
            ),
        )
        wire.sendJson(
            Json.obj(
                "allowed" to (config.allowCamera && config.cameraSupported),
                "cameras" to emptyList<Any>(),
            ),
        )
        wire.sendJson(
            Json.obj(
                "allowed" to (config.allowMicrophone && config.audioSupported),
                "devices" to emptyList<Any>(),
            ),
        )
    }

    // ---------------- 会话控制消息 ----------------

    private enum class SessionMessageOutcome { Handled, EndSession, Unknown }

    private fun readLoop(wire: Wire, clipboard: ClipboardChannel) {
        var unknownWarned = false
        while (sessionOpen && running) {
            clipboard.poll(System.currentTimeMillis())
            val frame = try {
                wire.read(READ_POLL_MS)
            } catch (e: EOFException) {
                noteSessionFailure("对端关闭了会话通道")
                return
            }
            if (frame == null) continue
            if (frame.isEmpty()) continue
            if (MediaHeader.isMedia(frame)) continue // 主控端不发媒体（当前只有被控端→主控端）

            val root = try {
                Json.parse(String(frame, StandardCharsets.UTF_8)) as? Map<*, *> ?: continue
            } catch (_: RuntimeException) {
                continue
            }
            val outcome = dispatchSessionMessage(frame, root, wire, clipboard)
            if (outcome == SessionMessageOutcome.EndSession) {
                sessionFailure = null
                return
            }
            if (outcome == SessionMessageOutcome.Handled) continue

            if (!unknownWarned) {
                unknownWarned = true
                sendError(wire, "VERSION_UNSUPPORTED", "未知会话消息（已忽略）", fatal = false)
            }
        }
    }

    private fun dispatchSessionMessage(
        frame: ByteArray,
        root: Map<*, *>,
        wire: Wire,
        clipboard: ClipboardChannel,
    ): SessionMessageOutcome {
        val clipboardKind = ClipboardMsg.classify(root)
        if (clipboardKind != null) {
            handleClipboard(clipboardKind, root, clipboard)
            return SessionMessageOutcome.Handled
        }
        if (root.str("kind") != null || (root["text"] != null && root["seq"] != null)) {
            dispatchInput(frame, root)
            return SessionMessageOutcome.Handled
        }
        if (isBye(root)) return SessionMessageOutcome.EndSession
        if (isCameraMessage(root)) {
            handleCamera(root, wire)
            return SessionMessageOutcome.Handled
        }
        if (isAudioMessage(root)) {
            handleAudio(root, wire)
            return SessionMessageOutcome.Handled
        }
        // 已知的"推送/请求但不改变被控状态"的消息：视频反馈、关键帧请求、可视区、
        // 客户端 START。静默消费，不发错误——它们不是协议违规。
        // session.grant 不在这张表里：输入租约整族已删除（2026-12-18，复审 R-14），
        // 全仓没有生产者；真有老端发来就按「不认识的会话消息」回一条 VERSION_UNSUPPORTED，
        // 那比假装认识它更诚实。
        if (isIgnorableClientMessage(root)) return SessionMessageOutcome.Handled
        return SessionMessageOutcome.Unknown
    }

    private fun handleClipboard(kind: Int, root: Map<*, *>, channel: ClipboardChannel) {
        when (kind) {
            ClipboardMsg.CLIPBOARD -> {
                val notice = ClipboardMsg.parseNotice(root) ?: return
                channel.onNotice(notice)
                android.util.Log.i(
                    "nycdesk",
                    "clipboard_notice seq=${notice.seq} formats=${notice.formats.map { it.wire }}",
                )
            }
            ClipboardMsg.CLIPBOARD_GET -> {
                val request = ClipboardMsg.parseGet(root) ?: return
                channel.onGet(request)
            }
            ClipboardMsg.CLIPBOARD_DATA -> {
                val data = ClipboardMsg.parseData(root) ?: return
                android.util.Log.i(
                    "nycdesk",
                    "clipboard_data format=${data.format.wire} total=${data.total} err=${data.errorCode}",
                )
                channel.onData(data)
            }
        }
    }

    private fun dispatchInput(frame: ByteArray, root: Map<*, *>) {
        val event = HostInput.parse(frame)
        if (event === HostInput.Event.Ignore) return
        // 注入后端不可用时在**这里**拒，不把事件交给它再指望它自己拒绝：主机侧要能数出来
        // 「主控端发了、本端一条都没落地」，而不是所有计数都正常、屏幕却不动。
        if (!input.isReady()) {
            inputRejected++
            return
        }
        val seq = root.long("seq")
        try {
            dispatcher.dispatch(event, seq)
        } catch (_: Exception) {
            // 注入实现抛异常不能杀会话：断开一次被控的代价远大于"这一次点击没落地"。
        }
    }

    private fun isBye(root: Map<*, *>): Boolean {
        val code = root["code"]
        val reason = root["reason"]
        if (code == null && reason == null) return false
        // keyframe_request 也带 reason；用 frame_id/stream_id 把它分出去，否则一次
        // "请给我关键帧"会被当成 BYE，会话直接关掉。
        if (root["frame_id"] != null || root["stream_id"] != null) return false
        return true
    }

    /**
     * camera_start 的 camera_id 是**可选**的（空 = 任选第一台，生成器会省略该键），
     * 所以判别不能只看 camera_id：start 带 width/height/fps/kbps，stop 带 camera_id 而不带这些。
     */
    private fun isCameraMessage(root: Map<*, *>): Boolean =
        root["camera_id"] != null || (root["width"] != null && root["height"] != null && root["fps"] != null)

    /** 同理：audio_start 的 audio_id 可选（空 = 系统默认设备），kbps 是它的判别键。 */
    private fun isAudioMessage(root: Map<*, *>): Boolean =
        root["audio_id"] != null || root["kbps"] != null

    private fun handleCamera(root: Map<*, *>, wire: Wire) {
        if (root["state"] != null) return // camera_state 是 server→client，客户端不该发
        val cameraId = root.str("camera_id").orEmpty()
        val isStart = root["width"] != null || root["height"] != null ||
            root["fps"] != null || root["kbps"] != null
        if (!isStart) {
            wire.sendJson(
                Json.obj(
                    "state" to "Stopped",
                    "camera_id" to cameraId.ifBlank { "default" },
                ),
            )
            return
        }
        if (!config.allowCamera) {
            wire.sendJson(
                Json.obj(
                    "state" to "Denied",
                    "error_code" to "CAMERA_DENIED",
                    "message" to HostTexts.CAMERA_DENIED,
                ),
            )
            return
        }
        wire.sendJson(
            Json.obj(
                "state" to "Error",
                "error_code" to "CAPABILITY_UNSUPPORTED",
                "message" to HostTexts.CAMERA_UNSUPPORTED,
            ),
        )
    }

    private fun handleAudio(root: Map<*, *>, wire: Wire) {
        if (root["state"] != null || root["sample_rate"] != null) return
        val audioId = root.str("audio_id").orEmpty()
        val isStart = root["kbps"] != null
        if (!isStart) {
            wire.sendRawJson(
                AudioMsg.state(AudioMsg.STATE_STOPPED, audioId = audioId.ifBlank { "default" }),
            )
            return
        }
        if (!config.allowMicrophone) {
            wire.sendRawJson(
                AudioMsg.state(
                    AudioMsg.STATE_DENIED,
                    errorCode = AudioMsg.ERROR_DENIED,
                    message = HostTexts.MICROPHONE_DENIED,
                ),
            )
            return
        }
        wire.sendRawJson(
            AudioMsg.state(
                AudioMsg.STATE_ERROR,
                errorCode = "CAPABILITY_UNSUPPORTED",
                message = HostTexts.MICROPHONE_UNSUPPORTED,
            ),
        )
    }

    private fun isIgnorableClientMessage(root: Map<*, *>): Boolean =
        root["recv_bytes"] != null ||          // session.video_feedback
            root["frame_id"] != null ||        // session.keyframe_request
            root["left"] != null ||            // session.viewport
            root["session_id"] != null ||      // session.start（客户端侧）
            (root["seq"] != null && root["text"] == null)

    private fun sendError(wire: Wire, code: String, message: String, fatal: Boolean) {
        runCatching {
            wire.sendJson(
                Json.obj(
                    "code" to code,
                    "message" to message,
                    "fatal" to fatal,
                ),
            )
        }
    }

    // ---------------- 媒体发送 ----------------

    private fun startWriter(wire: Wire, queue: HostFrameQueue): Thread {
        val thread = Thread({
            while (sessionOpen && running) {
                val frame = queue.take(WRITE_POLL_MS) ?: continue
                val frameId = frameIds.incrementAndGet()
                val timestampMs = if (frame.ptsUs > 0L) {
                    frame.ptsUs / 1_000L
                } else {
                    System.nanoTime() / 1_000_000L
                }
                try {
                    for (packet in HostMedia.packetize(frame, frameId, timestampMs, displayId = 0)) {
                        wire.send(packet)
                    }
                } catch (e: Exception) {
                    noteSessionFailure("发送画面失败：${e.javaClass.simpleName} ${e.message.orEmpty()}".trim())
                    closeClient()
                    return@Thread
                }
            }
        }, "nycdesk-host-writer").apply {
            isDaemon = true
            start()
        }
        return thread
    }

    /**
     * 只记**第一条**失败原因：起因（采集端报错）必须赢过后果（通道关闭 / 发送失败）。
     *
     * 为什么不能直接赋值：采集端报错时先记原因再关 socket，而读循环看到的是 EOF 还是
     * SocketException 取决于时序（2026-12-10 CI 的 2 核机器上走到了 EOF），
     * 直接赋值会让后到的"对端关闭了会话通道"盖掉"屏幕录制被撤销"这种用户能处置的事实。
     */
    private fun noteSessionFailure(message: String) {
        if (sessionFailure == null) sessionFailure = message
    }

    private fun closeClient() {
        runCatching { clientSocket?.close() }
    }

    private fun remaining(deadline: Long): Long {
        val remain = deadline - System.currentTimeMillis()
        if (remain <= 0) return 1L
        return remain
    }

    // ---------------- 字节流 ----------------

    private class Rejected(message: String) : Exception(message)

    /**
     * 一条已建好的会话流：4 字节长度分帧（[Framing]），收发都在这一层。
     * 写锁是必须的：握手后的 JSON 回复在会话线程，媒体包在写线程，两条线程共用一个流。
     */
    private class Wire(private val socket: SSLSocket) {
        private val reader = FrameReader()
        private val pending = ArrayDeque<ByteArray>()
        private val writeLock = Any()
        private val input = socket.inputStream
        private val output = socket.outputStream
        private val buffer = ByteArray(16 * 1024)

        /** 在 [timeoutMs] 内读一条完整帧；超时返回 null（已收到的半帧留在解析器里）。 */
        fun read(timeoutMs: Long): ByteArray? {
            if (pending.isNotEmpty()) return pending.removeFirst()
            val deadline = System.currentTimeMillis() + timeoutMs
            while (true) {
                val remain = deadline - System.currentTimeMillis()
                if (remain <= 0) return null
                socket.soTimeout = remain.coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
                val count = try {
                    input.read(buffer)
                } catch (e: SocketTimeoutException) {
                    return null
                }
                if (count < 0) throw EOFException("对端关闭了会话通道")
                reader.feed(buffer.copyOf(count)).forEach { pending.addLast(it) }
                if (pending.isNotEmpty()) return pending.removeFirst()
            }
        }

        fun send(payload: ByteArray) {
            val framed = Framing.appendFrame(payload)
            synchronized(writeLock) {
                output.write(framed)
                output.flush()
            }
        }

        fun sendJson(value: Any?) {
            send(Json.stringify(value).toByteArray(StandardCharsets.UTF_8))
        }

        /** 发一条**已经是 JSON 文本**的消息（协议层 builder 的产物，如 AudioMsg.state）。 */
        fun sendRawJson(json: String) {
            send(json.toByteArray(StandardCharsets.UTF_8))
        }
    }

    companion object {
        const val DEFAULT_PORT: Int = 7812
        const val PROTOCOL_VERSION: Int = 2
        private const val SRP_MODULUS_BYTES = 256
        private const val ACCEPT_POLL_MS = 500
        private const val READ_POLL_MS = 250L
        private const val WRITE_POLL_MS = 200L
        private const val ACCEPT_JOIN_MS = 2_000L
        private const val WRITER_JOIN_MS = 1_000L
        private const val MAX_PENDING_HANDSHAKES = 8
    }
}

/**
 * SRP 客户端 nonce 的反重放窗口（64 条，够覆盖一次重连风暴）。
 *
 * 判据：0 与重复值拒绝；窗口满时淘汰最旧的。
 * 它的价值是让"把整次握手录下来重放"在 SRP 运算之前就被拒绝。
 */
internal class HostReplayWindow(private val capacity: Int = 64) {

    private val seen = LinkedHashSet<Long>()

    @Synchronized
    fun accept(nonce: Long): Boolean {
        if (nonce == 0L) return false
        if (seen.contains(nonce)) return false
        seen.add(nonce)
        if (seen.size > capacity) {
            val oldest = seen.iterator()
            oldest.next()
            oldest.remove()
        }
        return true
    }

    @get:Synchronized
    val size: Int get() = seen.size
}
