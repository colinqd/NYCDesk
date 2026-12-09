package com.nycdesk.app.net

import com.nycdesk.app.crypto.DeviceIdentity
import com.nycdesk.app.crypto.IdentityProvider
import com.nycdesk.app.crypto.IdentityState
import com.nycdesk.app.crypto.KeystoreIdentityProvider
import com.nycdesk.app.crypto.publicKeyOrNull
import com.nycdesk.app.protocol.Candidate
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.protocol.Reply
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.Closeable
import java.io.EOFException
import java.io.IOException
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets
import java.security.cert.CertificateException
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket
import kotlin.random.Random

/**
 * 被控端的信令注册：TLS 1.3 + 服务器 pin → `signaling.register`，断线自动重连并重新注册。
 *
 * ## 为什么需要它
 *
 * 被控端挂到信令服务器上，主控端才可能只凭配对码找到它（`signaling.lookup`）。注册记录在
 * 服务端有 30s 的心跳窗口（`protocol.toml` 的 `signaling_heartbeat_timeout_ms`），
 * 连接一断（Wi-Fi 漫游、NAT 重绑定、服务端重启）记录就会被 Sweep 删掉。如果只注册一次就
 * 不管，表现是「被控端界面一切正常，但所有主控端都查不到这台机器」—— 这正是桌面端 P0 事故
 * 的形态（`native/common/src/signaling/link_supervisor.cpp` 的文件头）。所以重连不是增强项，
 * 是注册功能的一部分。
 *
 * ## 安全口径（一条都不放宽）
 *
 *   - **服务器身份只认 pin**：pin 来自既有的服务器列表（[ServerBook.Entry.pin]，NYCD-186），
 *     没有 pin 的条目根本不许选中使用，这里也不连 —— 不提供「跳过校验」的开关。
 *   - **安全失败不重试**：pin 不匹配、证书链不完整、身份变化、服务端明确拒绝（如
 *     `PAIR_CODE_TAKEN`）都是**终态**（[State.Refused]）。把它们塞进退避重连，用户看到的就是
 *     「正在重连…」永远转下去，而真正的原因（证书不对/码被占）被洗掉了（NYCD-34 的教训）。
 *   - **重试分类用白名单**：只有网络类异常与服务端 `errors.toml` 标了 `retryable=true` 的
 *     错误码才重试；其余一律终态。
 *   - 配对码只存在内存里，不进日志、不进 [State] 之外的任何地方（[State.Online.pairCode]
 *     是给被控页显示用的，用户本来就要把它念给主控端）。
 *
 * ## 接线（191 用一行）
 *
 * ```kotlin
 * private val registration = HostRegistration().attach { hostUiController.onRegistration(it) }
 * // 「允许被控」时：registration.start(HostRegistration.Request(server, pairCode, listenPort, sessionPin))
 * // 「断开被控」时：registration.stop()
 * ```
 *
 * 状态回调发生在**后台线程**（注册线程）；[HostUiController] 自己 post 到主线程。
 *
 * 纯 Kotlin（除 TLS socket 与 NetworkInterface 外零 Android 依赖），JVM 单测用假连接直接驱动。
 */
class HostRegistration(
    private val links: LinkFactory = TlsLinkFactory(),
    private val identity: IdentityProvider = KeystoreIdentityProvider(),
    private val addresses: LocalAddresses = LocalAddresses.System,
    private val retry: RetryConfig = RetryConfig(),
    private val sleeper: Sleeper = Sleeper.ThreadSleep,
    private val clock: () -> Long = { System.nanoTime() / 1_000_000L },
) {

    /** 一次「允许被控」的输入。服务器与 pin 必须来自既有的服务器列表，不另开一份配置。 */
    data class Request(
        val server: ServerBook.Entry,
        /** 用户在设置里设的配对码（6 或 8 位；这里只做规范化与格式校验）。 */
        val pairCode: String,
        /** 会话端口（191 的 HostSession 正在监听的端口）。 */
        val listenPort: Int,
        /**
         * 会话证书的 SPKI pin（191 的 TLS server 证书）。服务器会把它随 lookup 回传给主控端，
         * 用户只输配对码时，主控端靠它钉住这台手机。null = 还没有证书（还没开始监听）。
         */
        val sessionPin: String? = null,
        /** 对外公布的地址；null = 枚举本机局域网 IPv4。走隧道/端口映射时由 191 显式给。 */
        val advertise: String? = null,
        val capabilities: List<String> = listOf("input", "video"),
        val profile: String = "office",
        /** 签名 manifest 为这个地址给出的 pin（由 191 从 [ServerIdentity]/manifest 取；null = 没有）。 */
        val manifestPin: String? = null,
    )

    /** 注册状态。界面只读这个，不自己拼「已注册/重连中」。 */
    sealed class State {
        /** 没开始过，或已 stop。 */
        object Idle : State()
        object Stopped : State()

        /** 正在建 TLS / 注册。 */
        data class Connecting(val server: String, val attempt: Int) : State()

        /**
         * 服务器已确认注册。**这是主控端能凭配对码查到本机的唯一状态。**
         *
         * [addresses] 是登记的候选（`addr:port`），界面要显示出来：用户得把它连同配对码
         * 一起交给主控端（同局域网时主控端也可能直接连这个地址）。
         */
        data class Online(
            val server: String,
            val deviceId: String,
            val pairCode: String,
            val addresses: List<String>,
            val tlsVersion: String?,
            val verifiedPin: String?,
            /** 没有可连接地址时的提示（服务器已注册，但没人连得进来）。 */
            val note: String?,
        ) : State()

        /** 连接断了，正在退避重连。原因如实带出（不许写成「正在重连」了事）。 */
        data class Reconnecting(
            val server: String,
            val reason: String,
            val attempt: Int,
            val retryInMs: Long,
        ) : State()

        /** 终态：安全/配置原因，重试不会变好。界面必须把 [reason] 原样显示。 */
        data class Refused(val server: String, val code: String, val reason: String) : State()
    }

    /** 心跳/退避参数。只被被控端使用，不需要三端一致，所以不进协议。 */
    data class RetryConfig(
        /** 服务端窗口 30s；3s 一次心跳留了 10 次余量（与桌面宿主同值）。 */
        val heartbeatMs: Long = 3_000L,
        val backoffFirstMs: Long = 1_000L,
        val backoffMaxMs: Long = 30_000L,
        /** 抖动百分比：0 = 关闭（测试用确定性）。 */
        val jitterPercent: Int = 20,
        /** 单步最短等待，防止病态参数把线程变成忙转。 */
        val minStepMs: Long = 50L,
    )

    /** 线程睡眠的唯一入口（测试传空实现，重连流程可以零等待跑完）。 */
    fun interface Sleeper {
        fun sleep(ms: Long)

        companion object {
            val ThreadSleep = Sleeper { ms -> Thread.sleep(ms.coerceAtLeast(1L)) }
        }
    }

    /** 建连接。生产实现是 [TlsRegistrationLink]；测试注入假实现。 */
    fun interface LinkFactory {
        fun create(plan: RegistrationPlan): RegistrationLink
    }

    /** 注册要用的全部事实（校验完之后算出来，之后不再变）。 */
    data class RegistrationPlan(
        val serverHost: String,
        val serverPort: Int,
        val serverAddr: String,
        val pin: String,
        val deviceId: String,
        val publicKeySpki: ByteArray,
        val pairCode: String,
        val sessionPin: String?,
        val candidates: List<Candidate>,
        val capabilities: List<String>,
        val profile: String,
    ) {
        /** 界面要显示的候选（`addr:port`）。 */
        val addressText: List<String> get() = candidates.map { "${it.addr}:${it.port}" }
    }

    interface RegistrationLink : Closeable {
        fun connect()
        /** 在已建立的连接上注册；返回服务端确认的 device_id。 */
        fun register(plan: RegistrationPlan): String
        fun heartbeat()
        fun drop()
        val tlsVersion: String?
        val verifiedPin: String?
    }

    private val lock = Any()
    @Volatile private var listener: ((State) -> Unit)? = null
    @Volatile private var thread: Thread? = null
    @Volatile private var core: RegistrationCore? = null

    /** 绑定状态回调（191 的 [HostUiController] 适配处）。返回 this 以便链式接线。 */
    fun attach(listener: (State) -> Unit): HostRegistration {
        this.listener = listener
        return this
    }

    /** 开始注册；校验失败会**同步**回调 [State.Refused]（界面不用等一个线程空转）。 */
    fun start(request: Request) {
        val target = listener ?: error("先 attach 一个状态回调，再 start")
        stop()
        val prepared = prepare(request)
        if (prepared is Prepared.Failure) {
            target(prepared.state)
            return
        }
        val plan = (prepared as Prepared.Ready).plan
        val link = links.create(plan)
        val engine = RegistrationCore(plan, link, retry, clock, target)
        core = engine
        target(State.Connecting(plan.serverAddr, 1))
        thread = Thread({ drive(engine) }, "nycdesk-host-registration").apply {
            isDaemon = true
            start()
        }
    }

    /** 停止注册。断开被控 / 退出时必须调用；它会拆掉连接并让线程退出。 */
    fun stop() {
        val running = thread
        val engine = core
        thread = null
        core = null
        engine?.stop()
        // 先拆连接再等线程：线程可能正阻塞在 read 上，关掉 socket 才能让它出来。
        engine?.drop()
        running?.interrupt()
        if (running != null && running !== Thread.currentThread()) {
            runCatching { running.join(1_500L) }
        }
    }

    private fun drive(engine: RegistrationCore) {
        var wait = engine.step()
        while (!engine.isFinished) {
            if (Thread.currentThread().isInterrupted) return
            try {
                sleeper.sleep(wait)
            } catch (_: InterruptedException) {
                return
            }
            if (engine.isFinished) break
            wait = engine.step()
        }
    }

    // ---- 校验：所有「这次根本不该连」的理由都在这里，且都要能直接显示 ----

    private sealed class Prepared {
        class Ready(val plan: RegistrationPlan) : Prepared()
        class Failure(val state: State.Refused) : Prepared()
    }

    private fun prepare(request: Request): Prepared {
        val server = request.server
        val addr = server.addr
        val pin = try {
            val decision = ServerPinPolicy.decide(server.pin, request.manifestPin)
            // 没有 pin 的条目「可以保存，但不能被选中使用」（NYCD-186 口径）。注册更不允许：
            // 被控端把自己的地址交给一个没验过身份的服务器，等于把配对码的入口交给陌生人。
            if (!decision.identityKnown || decision.pin == null) {
                return Prepared.Failure(
                    State.Refused(
                        addr, "SERVER_PIN_MISSING",
                        "这台信令服务器还没有确认身份（缺 pin），不能注册。先在「设置 → 信令服务器」里确认它的指纹。",
                    ),
                )
            }
            decision.pin
        } catch (e: IllegalArgumentException) {
            return Prepared.Failure(State.Refused(addr, "SERVER_PIN_INVALID", e.message ?: "服务器 pin 格式不对"))
        }

        val pairCode = ConnectCode.normalize(request.pairCode)
        if (!ConnectCode.isValid(pairCode)) {
            return Prepared.Failure(
                State.Refused(
                    addr, "PAIR_CODE_INVALID",
                    "配对码格式不对（应为 6 或 8 位字母数字）：先在「设置 → 被控端 → 配对码」里设一个。",
                ),
            )
        }
        if (request.listenPort !in 1..65_535) {
            return Prepared.Failure(
                State.Refused(addr, "PORT_INVALID", "会话端口不对（${request.listenPort}）：应在 1..65535。"),
            )
        }
        val sessionPin = request.sessionPin?.trim()?.takeIf { it.isNotEmpty() }?.let {
            try {
                TlsPin.normalizePin(it)
            } catch (e: IllegalArgumentException) {
                return Prepared.Failure(
                    State.Refused(addr, "SESSION_PIN_INVALID", "会话证书指纹格式不对：${e.message ?: "应为 64 位 hex"}"),
                )
            }
        }
        val identityState = identity.loadOrCreate()
        val identity = (identityState as? IdentityState.Ready)?.identity
            ?: return Prepared.Failure(
                State.Refused(
                    addr, "IDENTITY_UNAVAILABLE",
                    "设备身份不可用（${(identityState as? IdentityState.Absent)?.reason ?: "未知原因"}），" +
                        "无法注册到信令服务器。重启 App 后再试。",
                ),
            )
        val spki = identityState.publicKeyOrNull
            ?: return Prepared.Failure(State.Refused(addr, "IDENTITY_UNAVAILABLE", "设备身份没有公钥，无法注册。"))

        val advertised = request.advertise?.trim()?.takeIf { it.isNotEmpty() }
        val hosts = if (advertised != null) listOf(advertised) else addresses.lanIpv4()
        val candidates = hosts.map {
            Candidate(addr = it, port = request.listenPort, proto = "tcp", kind = "host", priority = 100)
        }
        return Prepared.Ready(
            RegistrationPlan(
                serverHost = server.host,
                serverPort = server.port,
                serverAddr = addr,
                pin = pin,
                deviceId = DeviceIdentity.deviceIdFor("nycdesk-host", identity.fingerprintHex),
                publicKeySpki = spki,
                pairCode = pairCode,
                sessionPin = sessionPin,
                candidates = candidates,
                capabilities = request.capabilities,
                profile = request.profile,
            ),
        )
    }

    /**
     * 纯状态机：**一秒钟都不睡**，时间由 [clock] 给，IO 由 [RegistrationLink] 做。
     *
     * 这样「第几次失败、退避多长、下一状态是什么」能在 JVM 里用假时钟确定性地钉住；
     * 线程只负责「睡 wait、再 step 一次」。
     */
    internal class RegistrationCore(
        private val plan: RegistrationPlan,
        private val link: RegistrationLink,
        private val config: RetryConfig,
        private val clock: () -> Long,
        private val publish: (State) -> Unit,
    ) {
        var state: State = State.Idle
            private set

        /** 终态（Refused / Stopped）：驱动线程看到它就退出。 */
        var isFinished: Boolean = false
            private set

        private var attempts = 0
        private var nextAtMs = 0L
        private var stopped = false

        /** 立刻试一次（驱动线程的第一步），返回下一次该等的毫秒数。 */
        fun step(): Long {
            if (isFinished) return config.minStepMs
            val now = clock()
            return when (state) {
                is State.Online -> {
                    if (now < nextAtMs) waitFor(now) else heartbeat(now)
                }
                else -> {
                    if (now < nextAtMs) waitFor(now) else connectAndRegister(now)
                }
            }
        }

        fun stop() {
            if (isFinished) return
            isFinished = true
            stopped = true
            state = State.Stopped
            publish(state)
        }

        fun drop() {
            runCatching { link.drop() }
        }

        private fun heartbeat(now: Long): Long {
            return try {
                link.heartbeat()
                nextAtMs = now + config.heartbeatMs
                config.heartbeatMs
            } catch (e: Exception) {
                // 心跳失败只说明这条连接没了（漫游/NAT 重绑定/RTT 尖峰/服务端重启），不是这台机器下线。
                fail(e)
            }
        }

        private fun connectAndRegister(now: Long): Long {
            return try {
                link.connect()
                val deviceId = link.register(plan)
                attempts = 0
                state = State.Online(
                    server = plan.serverAddr,
                    deviceId = deviceId,
                    pairCode = ConnectCode.display(plan.pairCode),
                    addresses = plan.addressText,
                    tlsVersion = link.tlsVersion,
                    verifiedPin = link.verifiedPin,
                    note = if (plan.addressText.isEmpty()) NO_ADDRESS_NOTE else null,
                )
                emit()
                nextAtMs = now + config.heartbeatMs
                config.heartbeatMs
            } catch (e: Exception) {
                fail(e)
            }
        }

        private fun fail(error: Exception): Long {
            runCatching { link.drop() }
            val refusal = refusalOf(error)
            if (refusal != null) {
                isFinished = true
                state = State.Refused(plan.serverAddr, refusal.first, refusal.second)
                emit()
                return config.minStepMs
            }
            attempts++
            val wait = backoffMs(attempts)
            state = State.Reconnecting(plan.serverAddr, describe(error), attempts, wait)
            emit()
            nextAtMs = clock() + wait
            return wait
        }

        private fun waitFor(now: Long): Long =
            (nextAtMs - now).coerceAtLeast(config.minStepMs)

        /** 停止之后不再发状态：否则界面会从「已断开」跳回「正在重连」。 */
        private fun emit() {
            if (stopped) return
            publish(state)
        }

        /** 第 n 次失败（n 从 1 起）：1s → 2s → 4s → … → 封顶。 */
        internal fun backoffMs(attempt: Int): Long {
            var value = config.backoffFirstMs.coerceAtLeast(config.minStepMs)
            val cap = config.backoffMaxMs.coerceAtLeast(value)
            var index = 1
            while (index < attempt && value < cap) {
                value = if (value > cap / 2) cap else value * 2
                index++
            }
            val base = value.coerceAtMost(cap)
            if (config.jitterPercent <= 0) return base
            val span = base * config.jitterPercent / 100
            if (span <= 0L) return base
            return (base - span + Random.nextLong(span * 2 + 1)).coerceAtLeast(1L)
        }

        /**
         * **终态**判据（白名单的反面：只有明确「重试会变好」的才留在重试里）。
         *
         * 返回 null = 可重试；非 null = (错误码, 给用户看的话)。
         */
        internal fun refusalOf(error: Throwable): Pair<String, String>? {
            when (error) {
                is TlsPinMismatchException -> return "TLS_PIN_MISMATCH" to (error.message ?: "服务器身份与 pin 不符")
                is TlsIdentityChangedException -> return "TLS_IDENTITY_CHANGED" to (error.message ?: "服务器身份变了")
                is CertificateException -> {
                    val message = error.message ?: "证书校验失败"
                    val code = message.substringBefore(':', "TLS_CERTIFICATE_INVALID")
                    return code to message
                }
                is SignalingException -> {
                    // 服务端明确拒绝：只有 errors.toml 标了 retryable=true 的码才等下一轮。
                    if (error.code in RETRYABLE_CODES) return null
                    return error.code to "服务器拒绝了这次注册 [${error.code}]：${error.message}"
                }
                is IllegalArgumentException -> return "INVALID_CONFIG" to (error.message ?: "注册参数不合法")
                else -> return null
            }
        }

        private fun describe(error: Throwable): String = when (error) {
            is SocketTimeoutException -> "连接超时（${error.message ?: "对端没有应答"}）"
            is EOFException -> "服务器关闭了连接"
            // 服务端业务码要带着：只说「太快了」的话，用户与日志都看不出该等多久。
            is SignalingException -> "${error.code}: ${error.message}"
            else -> "${error.javaClass.simpleName}: ${error.message ?: "无详情"}"
        }

        companion object {
            /**
             * `errors.toml` 里 retryable=true 且注册路径真会遇到的码。
             *
             * `DEVICE_OFFLINE` 必须在里面：服务端 30s 没收到心跳会 Sweep 掉设备，之后每次 ping
             * 都回这个码。它是「重新注册就好」的信号，不是「这台机器不该在线」——
             * 少了它，一次长一点的网络抖动就会把被控端永久钉在「已拒绝」上。
             */
            internal val RETRYABLE_CODES =
                setOf("DEVICE_OFFLINE", "BUSY", "TIMEOUT", "NETWORK_UNREACHABLE", "RATE_LIMITED")

            internal const val NO_ADDRESS_NOTE =
                "服务器已确认注册，但本机没有可公布的局域网地址：主控端只能靠其它网络路径连入。"
        }
    }

    companion object {
        /** `HostRegistration` 的日志标签（不要打配对码/pin）。 */
        const val TAG = "NycDeskHostReg"
    }
}

/** 本机候选地址来源（测试注入固定列表，不读真实网卡）。 */
interface LocalAddresses {
    fun lanIpv4(): List<String>

    /** 真实网卡枚举：非回环、非链路本地（169.254/16）的 IPv4。 */
    object System : LocalAddresses {
        override fun lanIpv4(): List<String> = try {
            NetworkInterface.getNetworkInterfaces().toList()
                .filter { runCatching { it.isUp && !it.isLoopback }.getOrDefault(false) }
                .flatMap { nic -> nic.inetAddresses.toList() }
                .filter { address ->
                    address is java.net.Inet4Address && !address.isLoopbackAddress &&
                        !address.isLinkLocalAddress
                }
                .map { it.hostAddress ?: "" }
                .filter { it.isNotEmpty() }
                .distinct()
                .sorted()
        } catch (_: Exception) {
            emptyList()
        }
    }
}

/** 生产连接工厂：每个 plan 建一条 [TlsRegistrationLink]。 */
internal class TlsLinkFactory : HostRegistration.LinkFactory {
    override fun create(plan: HostRegistration.RegistrationPlan): HostRegistration.RegistrationLink =
        TlsRegistrationLink(plan.serverHost, plan.serverPort, plan.pin)
}

/**
 * 一条信令连接（TLS 1.3 + pin → NDJSON）。
 *
 * 为什么不复用 [SignalingClient]：那个类的公开面是**主控端**的（lookup/connect/relay），
 * 而注册需要带上 `pair_code`/`candidates`/`session_pin`（schema_rev 17/15）。把主控端的类扩成
 * 两个角色的超集，以后每次改注册字段都要先确认"会不会影响主控端"。这里只做注册这条线上
 * 真正用到的三件事：建连、注册、心跳。
 */
internal class TlsRegistrationLink(
    private val host: String,
    private val port: Int,
    private val pinHex: String,
    private val timeoutMs: Int = 10_000,
) : HostRegistration.RegistrationLink {

    private var socket: SSLSocket? = null
    private var raw: Socket? = null
    private var reader: BufferedReader? = null
    private var writer: BufferedWriter? = null

    override var tlsVersion: String? = null
        private set

    override var verifiedPin: String? = null
        private set

    override fun connect() {
        drop()
        val context = SSLContext.getInstance("TLS").apply {
            init(null, TlsPin.trustManagers(listOf(pinHex)), null)
        }
        val plain = Socket()
        raw = plain
        try {
            plain.connect(InetSocketAddress(host, port), timeoutMs)
        } catch (e: Exception) {
            drop()
            throw e
        }
        plain.soTimeout = timeoutMs
        val ssl = context.socketFactory.createSocket(plain, host, port, true) as SSLSocket
        try {
            try {
                ssl.enabledProtocols = arrayOf("TLSv1.3", "TLSv1.2")
            } catch (_: IllegalArgumentException) {
                // 设备协议列表不含 TLSv1.3 字面量时保留默认；服务端自己会拒绝低于 1.3 的握手。
            }
            ssl.startHandshake()
            tlsVersion = ssl.session.protocol
            val actual = TlsPin.identityPinOf(ssl.session.peerCertificates)
                ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 取不到服务端身份指纹")
            // 双保险：TrustManager 已经比过一次，这里再比一次。理由是注册是"把本机地址交给谁"
            // 的动作，一处回归就足以把配对码入口交出去；多一次比较不增加任何状态。
            if (actual != pinHex) throw TlsPinMismatchException(listOf(pinHex), actual)
            verifiedPin = actual
            socket = ssl
            raw = null
            reader = BufferedReader(InputStreamReader(ssl.inputStream, StandardCharsets.UTF_8))
            writer = BufferedWriter(OutputStreamWriter(ssl.outputStream, StandardCharsets.UTF_8))
        } catch (e: Exception) {
            runCatching { ssl.close() }
            throw unwrapTlsCause(e)
        }
    }

    override fun register(plan: HostRegistration.RegistrationPlan): String {
        send(Msg.envelope(Msg.SIGNALING_REGISTER, HostWire.registerBody(plan)))
        repeat(REPLY_DEPTH) {
            when (val reply = readReply()) {
                is Reply.Register -> return reply.deviceId
                is Reply.Error -> throw SignalingException(reply.code, reply.message)
                else -> Unit
            }
        }
        throw IOException("未收到 register_reply")
    }

    override fun heartbeat() {
        val nonce = System.nanoTime() and 0x7FFF_FFFFL
        send(Msg.ping(nonce, System.currentTimeMillis()))
        repeat(REPLY_DEPTH) {
            when (val reply = readReply()) {
                is Reply.Ping -> {
                    if (reply.nonce == nonce) return
                    throw IOException("ping 回包 nonce 不一致：期望 $nonce，实际 ${reply.nonce}")
                }
                is Reply.Error -> throw SignalingException(reply.code, reply.message)
                else -> Unit
            }
        }
        throw IOException("未收到 ping_reply")
    }

    override fun drop() {
        runCatching { socket?.close() }
        // 还在 TCP 建连/握手阶段的 socket 也要关：stop() 必须能立刻打断一次阻塞中的 connect。
        runCatching { raw?.close() }
        raw = null
        socket = null
        reader = null
        writer = null
    }

    override fun close() = drop()

    private fun send(line: String) {
        val target = writer ?: throw IOException("信令未连接")
        target.write(line)
        target.newLine()
        target.flush()
    }

    private fun readReply(): Reply {
        val source = reader ?: throw IOException("信令未连接")
        while (true) {
            val line = source.readLine() ?: throw EOFException("服务器关闭了连接")
            if (line.isNotBlank()) return Reply.parse(line)
        }
    }

    companion object {
        private const val REPLY_DEPTH = 16
    }
}

/**
 * `signaling.register` 的线格式。
 *
 * 字段名与取值以 `protocol/schema/protocol.toml` 为准（rev 19 起 `pair_code` 业务必填）。
 * 设备身份部分复用 [Msg.registerBody]，避免 device_id/pub_key 两种编码同时存在。
 */
internal object HostWire {
    fun registerBody(plan: HostRegistration.RegistrationPlan): Map<String, Any?> {
        val body = LinkedHashMap(Msg.registerBody(plan.deviceId, plan.publicKeySpki))
        body["pair_code"] = plan.pairCode
        body["candidates"] = plan.candidates.map {
            Json.obj(
                "addr" to it.addr,
                "port" to it.port,
                "proto" to it.proto,
                "kind" to it.kind,
                "priority" to it.priority,
            )
        }
        body["capabilities"] = plan.capabilities
        body["profile"] = plan.profile
        plan.sessionPin?.let { body["session_pin"] = it }
        return body
    }
}
