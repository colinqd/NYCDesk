package com.nycdesk.app.net

import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketTimeoutException
import java.security.SecureRandom

/**
 * 一张 UDP 收发口：映射探测、打洞、可靠流三段共用同一份抽象。
 *
 * 生产实现是 [SocketIo]，它包住**同一张** socket —— NAT 映射是按 socket 算的，探测换一张
 * 就等于换了一个公网端口，打洞就对不上了。单测实现是脚本化的假传输，能把重传、txid 错配、
 * 发不出去、迟到回包这些真机上偶发的路径确定性钉死。
 */
interface UdpIo {
    fun send(datagram: ByteArray, host: String, port: Int)

    /**
     * 收一条数据报；超时返回 null（调用方按 deadline 决定还要不要再来一次）。
     *
     * `timeoutMs <= 0` = **不阻塞**：把已经排队的抽干就返回 null。这与 native
     * `RecvFrom(…, 0)`（0 超时的 select）同义，打洞与可靠流的收包循环都靠它
     * 「抽干队列再推进状态机」。生产实现必须真的做到 —— Java 的 `setSoTimeout(0)`
     * 是**无限等待**，照抄它会让循环在最后一条包之后永久卡住（F5 现场）。
     */
    fun receive(timeoutMs: Int): Datagram?

    /**
     * 这张口在本端绑定到的 UDP 端口（NYCD-166）。**打洞端点里必须带上它**：
     * 对端拿到本端的内网 `ip:port` 才能在同网段那条路上先出手；没有端口，
     * 对端只能等本端先打出的包（peer-reflexive）—— 那条路要多一个 RTT 才成立。
     * null = 传输替身没有这个概念（单测里的脚本化 io）。
     */
    fun localPort(): Int? = null

    /** 关掉这张收发口。假传输不需要做什么，所以缺省是空操作。 */
    fun close() {}

    class Datagram(val bytes: ByteArray, val length: Int, val host: String, val port: Int)

    /** 生产用的那张 socket；调用方负责 `use {}` 关它。 */
    class SocketIo(private val socket: DatagramSocket) : UdpIo {
        override fun send(datagram: ByteArray, host: String, port: Int) {
            socket.send(DatagramPacket(datagram, datagram.size, InetAddress.getByName(host), port))
        }

        override fun localPort(): Int? = socket.localPort.takeIf { it > 0 }

        override fun close() {
            try {
                socket.close()
            } catch (_: IOException) {
            }
        }

        override fun receive(timeoutMs: Int): Datagram? {
            val buffer = ByteArray(MAX_DATAGRAM)
            val packet = DatagramPacket(buffer, buffer.size)
            // 0 在这里的语义是「不阻塞」（见接口注释），而 Java 的 setSoTimeout(0) 是**无限等待**。
            // 两者正好相反，代价是 2026-12-21 的现场：客户端打洞循环抽完对端最后一条探测后卡在
            // receive(0) 里，自己的 3 秒截止一次都没被检查，一直等到外层 8 秒总预算判死
            // （punch_deadline）回落直连 —— 而宿主 5 秒前就已经宣布 udp_punched 了。
            // 1ms 是 Java 能给的最小非零超时：它让「抽干」成立，代价是每次多一次 1ms 的等待。
            socket.soTimeout = if (timeoutMs <= 0) 1 else timeoutMs
            return try {
                socket.receive(packet)
                Datagram(buffer, packet.length, packet.address.hostAddress ?: "", packet.port)
            } catch (_: SocketTimeoutException) {
                null
            }
        }
    }

    companion object {
        const val MAX_DATAGRAM = 1500
    }
}

/**
 * 映射探测（NYCD-158）：问 STUN 服务器"我从公网看是谁"，并判本端 NAT 的映射行为。
 *
 * 为什么 Android 侧必须自己测，而不是信对端或服务器的说法：打洞能不能成立，取决于**本端**
 * 的映射是不是端口相关型。对称型 NAT 后面这一端，对端从 srflx 打过来的包永远到不了
 * （对端看到的是另一条映射），于是 native 那边会白打 3 秒再报超时——用户看到的是"连接超时"，
 * 而真相是"这台机器在对称型 NAT 后面，只能走中继"。测出来才能把话说清、才能提前判死。
 *
 * 判据与 native 的 `ProbeReflexiveAddress`（`native/common/src/transport/udp_punch.cpp`）同口径：
 *   1. 向 STUN 服务器要一次映射（srflx）；
 *   2. 再向"另一个目标"要一次，目标按 [secondTargetPreference] 的顺序挑；
 *   3. 两次的公网 ip:port 相同 → 映射与目标无关（锥型，可打）；不同 → 端口相关型（对称型）。
 *      只用一个 IP 无法区分"按 IP 相关"与"端点无关"，两者在打洞可行性上等价，所以都报
 *      [NatMapping.EndpointIndependent]，与 native 一致。
 *
 * 节点地址全部由参数传入，不在这里写死任何 IP：用户自己搭国内服务端时只改配置。
 */
object StunProbe {
    /** 单次等待上限。500ms 是"公网一个来回（含 200ms 级跨境 RTT）还留一倍余量"的取法。 */
    const val DEFAULT_TIMEOUT_MS = 500

    /**
     * 每个目标试几次。
     *
     * 与 native 的 `QueryStun`（一次）不同，这里刻意多一次：实测链路上 1% 丢包就能让单次探测
     * 失败，而"STUN 丢了一个包"被报成"你的网络不支持打洞"是最不该发生的误判。
     */
    const val DEFAULT_ATTEMPTS = 2

    private val RANDOM = SecureRandom()

    private class Query(
        val ok: Boolean,
        val result: Stun.BindingResult?,
        val rttMs: Long,
        val detail: String,
    )

    /**
     * 探测本端映射与映射行为。
     *
     * 第二目标的优先级是**服务端说的 > 用户说的 > 约定**（见 [StunProbe.secondTargetPreference]）。
     *
     * @param secondTarget 手工指定的第二目标（`host:port`）。null = 不用。它排在 OTHER-ADDRESS
     *   之后：服务端给的 OTHER-ADDRESS 是 RFC 5780 的正式语义，而手工目标是在服务端没开第二条腿
     *   （实测 `100.27.204.28` 只放行了 3478）时的兜底手段。
     * @param nowMs 单调毫秒时钟（注入为了单测不必真等 500ms）。
     * @param txid 事务 ID 源（注入为了让单测拿到确定的字节）。
     */
    fun probe(
        io: UdpIo,
        serverHost: String,
        serverPort: Int,
        secondTarget: String? = null,
        timeoutMs: Int = DEFAULT_TIMEOUT_MS,
        attempts: Int = DEFAULT_ATTEMPTS,
        nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
        txid: () -> ByteArray = { randomTxid() },
    ): StunProbeResult {
        if (serverHost.isBlank() || serverPort !in 1..65535) {
            // 没配置不是"网络故障"：这条原因直接说出来，否则用户会去查路由器和防火墙。
            return StunProbeResult(
                false, null, NatMapping.Unknown, 0, "",
                "未配置 STUN 服务器地址（host='$serverHost' port=$serverPort）：" +
                    "端点配置或信令侧都没给可用的 stun，打洞无法开始",
            )
        }
        val first = query(io, serverHost, serverPort, timeoutMs, attempts, nowMs, txid)
        val firstResult = first.result
        val mapped = firstResult?.mapped
        if (!first.ok || mapped == null) {
            return StunProbeResult(false, null, NatMapping.Unknown, 0, "", first.detail)
        }
        val second = secondTargetPreference(serverHost, serverPort, firstResult.other, secondTarget)
            ?: return StunProbeResult(
                true, mapped, NatMapping.Unknown, first.rttMs, "",
                "srflx=${mapped.host}:${mapped.port} mapping=Unknown（第二目标 '$secondTarget' 不是 host:port）",
            )
        val target = "${second.host}:${second.port}"
        val again = query(io, second.host, second.port, timeoutMs, attempts, nowMs, txid)
        val secondMapped = again.result?.mapped
        if (!again.ok || secondMapped == null) {
            return StunProbeResult(
                true, mapped, NatMapping.Unknown, first.rttMs, target,
                "srflx=${mapped.host}:${mapped.port} second=$target mapping=Unknown" +
                    "（第二目标无回包，映射行为不明：${again.detail}）",
            )
        }
        val mapping = if (secondMapped.host == mapped.host && secondMapped.port == mapped.port) {
            NatMapping.EndpointIndependent
        } else {
            NatMapping.AddressPortDependent
        }
        return StunProbeResult(
            true, mapped, mapping, first.rttMs, target,
            "srflx=${mapped.host}:${mapped.port} second=$target second_srflx=${secondMapped.host}:${secondMapped.port}" +
                " mapping=${mapping.name} rtt=${first.rttMs}ms",
        )
    }

    /**
     * 一条候选链的探测结果：**用的是哪个、前面哪些被跳过、为什么**。
     *
     * 为什么必须把它做成结构体而不是只返回最后那个 [StunProbeResult]：换成第二个目标才成功时，
     * 用户面板上若不写"第一项为什么被跳过"，他没法判断是节点没开 UDP 还是自己配错了地址 ——
     * 而这两种处置完全相反。
     */
    data class Chain(
        val result: StunProbeResult,
        val target: PunchAddress?,
        val skipped: List<Skipped>,
        val tried: List<PunchAddress>,
        /**
         * 全失败时**最后一项**的原始 detail。
         *
         * 为什么单独留：笼统的"全都不通"对用户没用 —— 他要看的是最后那个地址为什么不通
         * （没开端口？被拦？地址写错？），那句话决定他去改什么。
         */
        val lastFailure: String = "",
    ) {
        /** 跳过项的短原因（稳定词，进面板）。 */
        data class Skipped(val target: PunchAddress, val reason: String)

        val ok: Boolean get() = result.ok

        /**
         * 面板/日志里的 `stun=` 那一段。
         *
         * 三条形状：
         *   * 第一项就成：`stun=host:port(default)` 或 `(config)`（由调用方决定后缀）；
         *   * 换过目标：`stun=<成功项>(fallback#2 from=<第一项> reason=unreachable)`；
         *   * 全失败：`stun=none tried=<a,b,c>`。
         */
        fun describe(signalingHost: String): String {
            if (!ok) {
                val triedText = tried.joinToString(",") { it.text() }
                return if (lastFailure.isBlank()) {
                    "stun=none tried=$triedText"
                } else {
                    "stun=none tried=$triedText detail=\"${lastFailure}\""
                }
            }
            val used = target ?: return "stun=none tried=" + tried.joinToString(",") { it.text() }
            if (skipped.isEmpty()) {
                return "stun=${used.text()}" + if (used.host == signalingHost) "(default)" else "(config)"
            }
            val previous = skipped.first().target
            val reason = skipped.first().reason
            return "stun=${used.text()}(fallback#${skipped.size + 1} from=${previous.text()} reason=$reason)"
        }
    }

    /**
     * 沿候选链探测：**每项 [timeoutMs]，失败换下一个**，最多 [maxTargets] 项。
     *
     * 换目标必须留痕（[Chain.describe]）：静默换会让"节点没开端口"和"地址写错"看起来一样。
     */
    fun probeChain(
        io: UdpIo,
        targets: List<PunchAddress>,
        timeoutMs: Int = DEFAULT_TIMEOUT_MS,
        maxTargets: Int = 3,
        attempts: Int = DEFAULT_ATTEMPTS,
        nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
        txid: () -> ByteArray = { randomTxid() },
    ): Chain {
        val tried = mutableListOf<PunchAddress>()
        val skipped = mutableListOf<Chain.Skipped>()
        var lastFailure = ""
        for (target in targets.take(maxTargets)) {
            if (tried.any { it.text() == target.text() }) continue
            tried += target
            val result = probe(
                io = io,
                serverHost = target.host,
                serverPort = target.port,
                timeoutMs = timeoutMs,
                attempts = attempts,
                nowMs = nowMs,
                txid = txid,
            )
            if (result.ok) {
                return Chain(result, target, skipped.toList(), tried.toList())
            }
            skipped += Chain.Skipped(target, if (target.valid) "unreachable" else "bad_target")
            lastFailure = result.detail
        }
        // 全败：把**最后一项**的原因原样带出去（"最后一个为什么不通"比"都不通"有用得多）。
        val last = skipped.lastOrNull()
        val detail = if (tried.isEmpty()) {
            "没有可用的 STUN 候选（列表为空）"
        } else {
            "全部 STUN 候选都不通（${tried.joinToString(",") { it.text() }}）"
        }
        return Chain(
            StunProbeResult(false, null, NatMapping.Unknown, 0, "", detail),
            null, skipped.toList(), tried.toList(), lastFailure,
        )
    }

    /**
     * 第二目标该打哪里：**服务端给的 OTHER-ADDRESS > 手工指定的 > 服务器端口 +1**。
     *
     * 为什么 OTHER-ADDRESS 优先：它是服务端自己声称的"换这个地址再问一次"（RFC 5780 §6.2），
     * 一定会走另一条腿；而"主端口 +1"是本仓库服务端的绑定约定，不是协议的一部分。
     * 手工目标排在它之后，是因为它属于"服务端没开第二条腿时的兜底"（实测那台服务器只放行了 3478）。
     *
     * 返回 null = 手工目标写错了（调用方要把它原样报出来，不能静默换成别的目标）。
     */
    internal fun secondTargetPreference(
        serverHost: String,
        serverPort: Int,
        other: Stun.Mapped?,
        explicit: String?,
    ): Stun.Mapped? {
        other?.let { if (it.port != 0) return it }
        if (explicit != null) {
            val host = explicit.substringBeforeLast(':')
            val port = explicit.substringAfterLast(':').toIntOrNull() ?: 0
            if (host.isBlank() || port !in 1..65535) return null
            return Stun.Mapped(host, port)
        }
        return Stun.Mapped(serverHost, if (serverPort < 65535) serverPort + 1 else serverPort)
    }

    /**
     * 问一个目标要一次映射。
     *
     * txid 必须逐字节对上才收：打洞阶段会并发探测多个目标，一条迟到的回包被当成别的目标的
     * 答案，就会把映射行为判反（对称型被判成锥型 → 白打 3 秒；锥型被判成对称型 → 明明能通
     * 却直接走中继）。逐字节比较是这两类错误唯一的拦口。
     */
    private fun query(
        io: UdpIo,
        host: String,
        port: Int,
        timeoutMs: Int,
        attempts: Int,
        nowMs: () -> Long,
        txid: () -> ByteArray,
    ): Query {
        var detail = "STUN 无回包（$host:$port）"
        for (attempt in 0 until attempts.coerceAtLeast(1)) {
            val id = txid()
            val request = Stun.buildBindingRequest(id)
            val started = nowMs()
            try {
                io.send(request, host, port)
            } catch (e: IOException) {
                return Query(false, null, 0, "STUN 请求发不出去（$host:$port）：${e.message}")
            }
            val deadline = started + timeoutMs
            while (nowMs() < deadline) {
                val remaining = (deadline - nowMs()).toInt().coerceAtLeast(1)
                val got = io.receive(remaining) ?: continue
                val parsed = Stun.parseBindingResponse(got.bytes, got.length, id) ?: continue
                return Query(true, parsed, nowMs() - started, "")
            }
            detail = "STUN 无回包（$host:$port，第 ${attempt + 1}/$attempts 次，每次 ${timeoutMs}ms）：" +
                "未开端口/被防火墙拦/地址写错"
        }
        return Query(false, null, 0, detail)
    }

    private fun randomTxid(): ByteArray =
        ByteArray(Stun.TXID_BYTES).also { RANDOM.nextBytes(it) }
}

/**
 * NAT 映射行为。名字与 `protocol/schema/protocol.toml` 的 `NatMapping` 枚举逐字一致：
 * 打洞阶段的 `PunchEndpoint.mapping` 上报的就是这些字符串。
 */
enum class NatMapping { Unknown, EndpointIndependent, AddressDependent, AddressPortDependent }

/**
 * 一次映射探测的结果。
 *
 * [ok] 只表示"拿到了自己的公网映射"；映射行为可能是 [NatMapping.Unknown]（第二目标没回包），
 * 这两件事必须分开——映射拿到了但行为不明，还能试打一轮；映射都没拿到，打洞一定打不出去。
 */
data class StunProbeResult(
    val ok: Boolean,
    val mapped: Stun.Mapped?,
    val mapping: NatMapping,
    /** 第一次探测的 RTT（毫秒）。0 = 没量到。它是打洞阶段日志里 rtt= 的第一个数。 */
    val rttMs: Long,
    /** 第二个目标（`host:port`），空 = 没试。 */
    val secondTarget: String,
    /** 人读原因/诊断数字；失败时给用户看的就是这一句，不许换成"连接超时"。 */
    val detail: String,
)
