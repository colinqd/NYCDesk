package com.nycdesk.app.net

import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketTimeoutException
import java.security.SecureRandom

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
 *   2. 再向"另一个目标"要一次：服务端给了 OTHER-ADDRESS 就用它，没有就用同 IP 的 port+1
 *      （本仓库服务端就是按主端口 +1 绑的第二条腿，见 `internal/stun/server.go`）；
 *   3. 两次的公网 ip:port 相同 → 映射与目标无关（锥型，可打）；不同 → 端口相关型（对称型）。
 *      只用一个 IP 无法区分"按 IP 相关"与"端点无关"，两者在打洞可行性上等价，所以都报
 *      [NatMapping.EndpointIndependent]，与 native 一致。
 *
 * 收发抽象成 [StunTransport] 有两个理由：本机 JVM 单测不可能真的有 NAT（假传输能把
 * 重传、txid 错配、截断包这些"真机上偶发"的路径钉死）；生产里同一张 socket 探测完要
 * **接着**用来打洞（NAT 映射是按 socket 的，换一张就等于换了一个公网端口）。
 *
 * 节点地址全部由参数传入，不在这里写死任何 IP：用户自己搭国内服务端时只改配置。
 */
interface StunTransport {
    fun send(datagram: ByteArray, host: String, port: Int)

    /** 收一条数据报；超时返回 null（调用方按 deadline 决定还要不要再来一次）。 */
    fun receive(timeoutMs: Int): Datagram?

    class Datagram(val bytes: ByteArray, val length: Int, val host: String, val port: Int)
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

    private const val MAX_DATAGRAM = 1500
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
     * @param secondTarget 第二目标（`host:port`）。null = 按服务端给的 OTHER-ADDRESS，没有就同 IP port+1。
     *   为什么允许外部指定：自建 STUN 往往只开了一个端口（实测 100.27.204.28 的 3479 无回包），
     *   这时映射行为测不出来；换一个**不同 IP** 的第二目标是同样有效的判据（对称型会给出不同端口）。
     * @param nowMs 单调毫秒时钟（注入为了单测不必真等 500ms）。
     * @param txid 事务 ID 源（注入为了让单测拿到确定的字节）。
     */
    fun probe(
        transport: StunTransport,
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
        val first = query(transport, serverHost, serverPort, timeoutMs, attempts, nowMs, txid)
        val firstResult = first.result
        val mapped = firstResult?.mapped
        if (!first.ok || mapped == null) {
            return StunProbeResult(false, null, NatMapping.Unknown, 0, "", first.detail)
        }
        // OTHER-ADDRESS 缺失时退回"服务器端口 + 1"：单 IP 部署的服务端就绑在主端口 +1 上，
        // 这是本仓库自己的约定，不是 RFC 的一部分，所以缺失时也要在 detail 里写清用了哪个目标。
        val second: Stun.Mapped = secondTarget?.let { explicit ->
            val host = explicit.substringBeforeLast(':')
            val port = explicit.substringAfterLast(':').toIntOrNull() ?: 0
            if (host.isBlank() || port !in 1..65535) {
                return StunProbeResult(true, mapped, NatMapping.Unknown, first.rttMs, "",
                    "srflx=${mapped.host}:${mapped.port} mapping=Unknown（第二目标 '$explicit' 不是 host:port）")
            }
            Stun.Mapped(host, port)
        } ?: firstResult.other?.takeIf { it.port != 0 }
            ?: Stun.Mapped(serverHost, if (serverPort < 65535) serverPort + 1 else serverPort)
        val target = "${second.host}:${second.port}"
        val again = query(transport, second.host, second.port, timeoutMs, attempts, nowMs, txid)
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
     * 问一个目标要一次映射。
     *
     * txid 必须逐字节对上才收：打洞阶段会并发探测多个目标，一条迟到的回包被当成别的目标的
     * 答案，就会把映射行为判反（对称型被判成锥型 → 白打 3 秒；锥型被判成对称型 → 明明能通
     * 却直接走中继）。逐字节比较是这两类错误唯一的拦口。
     */
    private fun query(
        transport: StunTransport,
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
                transport.send(request, host, port)
            } catch (e: IOException) {
                return Query(false, null, 0, "STUN 请求发不出去（$host:$port）：${e.message}")
            }
            val deadline = started + timeoutMs
            while (nowMs() < deadline) {
                val remaining = (deadline - nowMs()).toInt().coerceAtLeast(1)
                val got = transport.receive(remaining) ?: continue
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

    /** 生产用的传输：包住在**打洞也要用**的那张 socket 上（映射按 socket 算）。 */
    class SocketTransport(private val socket: DatagramSocket) : StunTransport {
        override fun send(datagram: ByteArray, host: String, port: Int) {
            socket.send(DatagramPacket(datagram, datagram.size, InetAddress.getByName(host), port))
        }

        override fun receive(timeoutMs: Int): StunTransport.Datagram? {
            val buffer = ByteArray(MAX_DATAGRAM)
            val packet = DatagramPacket(buffer, buffer.size)
            socket.soTimeout = timeoutMs
            return try {
                socket.receive(packet)
                StunTransport.Datagram(buffer, packet.length, packet.address.hostAddress ?: "", packet.port)
            } catch (_: SocketTimeoutException) {
                null
            }
        }
    }
}
