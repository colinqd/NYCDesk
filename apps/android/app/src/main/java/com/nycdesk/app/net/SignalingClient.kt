package com.nycdesk.app.net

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
import java.net.Socket
import java.nio.charset.StandardCharsets
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket

/**
 * 信令客户端：TCP + TLS 1.3 + SPKI pin → NDJSON 信封收发。
 *
 * 与服务端 internal/wire（TLS 1.3 / NDJSON）+ internal/app.Envelope 对齐；
 * 所有阻塞操作由调用方放到后台线程，本类不做线程调度。
 */
class SignalingClient(
    private val host: String,
    private val port: Int,
    /**
     * 这一跳的信任判决（见 [SignalingTrust]）：显式 pin / 签名 manifest → 严格校验，
     * 两者都没有 → 首次信任（TOFU）。
     *
     * 没有默认值：默认值只能是一个编译进来的开发 pin，而"生产忘了换"正是最贵的一类事故。
     * 判决由 [ServerIdentity] 算出来，本类只负责把它交给 JSSE。
     */
    private val trust: SignalingTrust,
    private val timeoutMs: Int = 10_000,
) : Closeable {
    private var socket: SSLSocket? = null
    private var reader: BufferedReader? = null
    private var writer: BufferedWriter? = null

    /** 实际协商到的 TLS 版本（如 TLSv1.3），仅 startHandshake 成功后非空。 */
    var negotiatedProtocol: String? = null
        private set

    /** 实际校验通过的叶子 SPKI pin（与 server.pin 一致）。 */
    var verifiedPin: String? = null
        private set

    /** 建连 + TLS 握手 + 身份校验；任一步失败抛 IOException/CertificateException。 */
    fun connect() {
        val context = SSLContext.getInstance("TLS").apply {
            init(null, trust.trustManagers(), null)
        }
        val raw = Socket()
        raw.connect(InetSocketAddress(host, port), timeoutMs)
        raw.soTimeout = timeoutMs
        val ssl = context.socketFactory.createSocket(raw, host, port, true) as SSLSocket
        try {
            // 服务端最低 TLS 1.3；显式优先 1.3，老设备不支持时沿用默认协商（由服务端拒绝低版本）。
            try {
                ssl.enabledProtocols = arrayOf("TLSv1.3", "TLSv1.2")
            } catch (_: IllegalArgumentException) {
                // 该设备协议列表不含 TLSv1.3 字面量，保留默认集合
            }
            ssl.startHandshake()
            negotiatedProtocol = ssl.session.protocol
            // 对端身份：链上有签发 CA 就是 CA，只有自签叶子就是叶子（见 TlsPin.identityOf）。
            verifiedPin = TlsPin.identityPinOf(ssl.session.peerCertificates)
            socket = ssl
            reader = BufferedReader(InputStreamReader(ssl.inputStream, StandardCharsets.UTF_8))
            writer = BufferedWriter(OutputStreamWriter(ssl.outputStream, StandardCharsets.UTF_8))
        } catch (e: Exception) {
            try { ssl.close() } catch (_: Exception) { }
            throw unwrapTlsCause(e)
        }
    }

    /**
     * 打洞端点交换（NYCD-158）：把自己的 endpoint 交给服务器，换回对端的那一份。
     *
     * 为什么走这条已 pin 的信令连接而不是另开一条：这条连接是本次会话唯一的、已经验证过
     * 身份的控制通道（[SignalingTrust]），打洞端点属于会话身份的一部分 —— 另开一条等于
     * 给"谁能告诉我往哪打"再造一个未验证的入口。
     */
    fun punchExchange(sessionId: String, local: com.nycdesk.app.protocol.PunchEndpoint, waitMs: Long = 2_000) =
        PunchExchange(send = { line -> send(line) }, receive = { receiveReply() })
            .exchange(sessionId, local, waitMs)

    /**
     * 只**提交**本端打洞端点，不等对端（NYCD-166）。
     *
     * 为什么需要"只发不收"：STUN 候选链在真机上可能耗 2~3 秒，而对端拿到本端端点后还要
     * 跑它自己那一轮探测。先发出去让两端的探测并行，探测完再用带映射的那一份覆盖提交
     * （服务端对重复提交是覆盖 + 再转推，见 registry.SubmitPunch）。在这里等 reply 会把
     * 并行的收益全部吃掉。
     */
    fun submitPunchOffer(sessionId: String, local: com.nycdesk.app.protocol.PunchEndpoint) {
        PunchExchange(send = { line -> send(line) }, receive = { null })
            .submit(sessionId, local)
    }

    /** 真实 ping/ping_reply 往返；nonce 回显一致才算链路按协议打通。 */
    fun ping(): Reply.Ping {
        val nonce = System.currentTimeMillis() and 0x7FFF_FFFFL
        send(Msg.ping(nonce, System.currentTimeMillis()))
        return when (val reply = receiveReply()) {
            is Reply.Ping -> {
                if (reply.nonce != nonce) throw IOException("ping 回包 nonce 不一致：期望 $nonce，实际 ${reply.nonce}")
                reply
            }
            is Reply.Error -> throw IOException("信令 ping 被拒：${reply.code} ${reply.message}")
            else -> throw IOException("ping 收到意外消息 id=$reply")
        }
    }

    /** 凭配对码查被控端；成功后返回含 candidates 的应答（随机码用后失效，自设码可重复查询）。 */
    fun lookup(code: String): Reply.Lookup {
        send(Msg.lookup(code, localAddress()))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Lookup -> return reply
                is Reply.Error -> throw IOException("配对失败 [${reply.code}] ${reply.message}")
                else -> Unit // 忽略心跳等非应答消息，继续找 lookup_reply
            }
        }
        throw IOException("未收到 lookup_reply")
    }

    /**
     * 注册本机设备身份。返回 `register_reply`；被拒（例如 schema 校验失败）抛带 code 的 IOException。
     *
     * 与 [lookup] 用同一套"忽略无关消息继续找应答"的循环：服务端会在同一连接上穿插心跳相关的
     * 消息，只读一条就断言是应答会在偶发时序下假失败。
     */
    fun register(deviceId: String, pubKeySpki: ByteArray?): Reply.Register {
        send(Msg.register(deviceId, pubKeySpki))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Register -> return reply
                is Reply.Error -> throw IOException("设备注册被拒 [${reply.code}] ${reply.message}")
                else -> Unit
            }
        }
        throw IOException("未收到 register_reply")
    }

    /**
     * 建会话并声明请求方公钥。
     *
     * 名字带 Session 是刻意的：本类另有一个无参 `connect()` 走 TCP+TLS，两者混用会在调用点
     * 看不出到底在建哪种连接，而"TLS 连上了"与"会话建上了"是完全不同的两件事。
     */
    fun connectSession(sessionId: String, deviceId: String, pubKeySpki: ByteArray?): Reply.Connect {
        send(Msg.connect(sessionId, deviceId, pubKeySpki))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Connect -> return reply
                is Reply.Error -> throw IOException("建会话被拒 [${reply.code}] ${reply.message}")
                else -> Unit
            }
        }
        throw IOException("未收到 connect_reply")
    }

    /**
     * 申请中继授权（`signaling.relay` 105）。返回 null = **本服务器没有启用中继**。
     *
     * 为什么 null 而不是抛异常：服务器没配中继（回 RELAY_REQUIRED）是"这台服务器不提供
     * 这条路"，调用方应当回落到直连候选 —— 那是中继支持之前的既有行为，一行未改。
     * 其余失败一律抛出，因为授权过期/被拒**不许**悄悄退回直连：用户在外面看到的就会是
     * 一次莫名其妙的直连超时，而真正的原因（票废了）被吞掉了。
     *
     * 授权是推送语义（105 由服务器按会话两端各签一张票后推回），没有独立 reply，所以这里
     * 与 [lookup] 用同一套"忽略无关消息、继续找目标"的循环。
     */
    fun requestRelay(sessionId: String): Reply.Relay? {
        send(Msg.relayRequest(sessionId))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Relay ->
                    if (reply.addr.isNotBlank() && reply.port in 1..65535 && reply.token.isNotEmpty()) {
                        return reply
                    }
                is Reply.Error -> {
                    if (reply.code == ERROR_RELAY_REQUIRED || reply.code == ERROR_VERSION_UNSUPPORTED) {
                        return null
                    }
                    throw SignalingException(reply.code, "中继申请被拒 [${reply.code}] ${reply.message}")
                }
                else -> Unit
            }
        }
        throw IOException("未收到中继授权（relay 105）")
    }

    private fun send(line: String) {
        val w = writer ?: throw IOException("信令未连接")
        w.write(line)
        w.newLine()
        w.flush()
    }

    private fun receiveReply(): Reply {
        val r = reader ?: throw IOException("信令未连接")
        while (true) {
            val line = r.readLine() ?: throw EOFException("信令连接被服务端关闭")
            if (line.isNotBlank()) return Reply.parse(line)
        }
    }

    private fun localAddress(): String =
        socket?.localSocketAddress?.toString()?.substringBefore(':') ?: ""

    override fun close() {
        try { socket?.close() } catch (_: Exception) { }
        socket = null
        reader = null
        writer = null
    }

    companion object {
        /**
         * `errors.toml` 的 RELAY_REQUIRED（id 8，既有错误码）：服务器没有配置中继
         * （`--relay-addr/--relay-port` 未给），客户端应回落到直连候选。
         */
        const val ERROR_RELAY_REQUIRED = "RELAY_REQUIRED"

        /**
         * `errors.toml` 的 VERSION_UNSUPPORTED（id 10）：服务端不认识 105。
         *
         * 对"申请中继"这个动作来说，它与 RELAY_REQUIRED 是同一件事（这台服务器没有中继这条路），
         * 只是原因不同（旧版本 vs 没配置）。按"没有授权 → 直连"处理，而不是让整条会话失败 ——
         * 中继支持之前的服务端必须继续能连。
         */
        const val ERROR_VERSION_UNSUPPORTED = "VERSION_UNSUPPORTED"
    }
}

/**
 * 把 JSSE 包在 `SSLHandshakeException` 里的**原因**剥出来。
 *
 * 握手失败时 JSSE 会把 TrustManager 抛的 `CertificateException` 放进 cause 里，
 * 外面那层 message 只有一句「Received fatal alert」，不含任何一个我们定义的 code。
 * 调用方要按 `TlsIdentityChangedException` / `TlsPinMismatchException` 分类处置，
 * 靠字符串匹配外层文案既脆又容易在 JDK 升级后静默失效（分类错 = 安全错误被洗成"连不上"）。
 */
internal fun unwrapTlsCause(e: Throwable): Throwable {
    var current: Throwable? = e
    while (current != null) {
        if (current is java.security.cert.CertificateException) return current
        val next = current.cause
        if (next === current) break
        current = next
    }
    return e
}

/**
 * 信令服务器回了一条带 code 的 error，且调用方需要按 code 分支。
 *
 * 目前只有中继申请用它（RELAY_REQUIRED = 没有中继，其余 = 真失败）。其余方法保持既有
 * 口径（把 code 拼进 IOException 文案）：统一改掉会让所有既有调用点的 catch 语义一起变，
 * 那不是这次要解决的事。
 */
class SignalingException(val code: String, message: String) : IOException(message)
