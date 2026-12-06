package com.nycdesk.app.net

import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketAddress

/**
 * 打洞通道（NYCD-158）：把已经存在的三段拼成"一条能交给会话 TLS 的原始流"。
 *
 * STUN 映射探测 → 打洞状态机 → 可靠有序流 → 一个 [Socket]。第四步之所以做成 `Socket` 而不是
 * 另起一套通道：会话 TLS（pin 校验、SRP、防重放）全部建立在 `Socket` 契约上，做成 Socket 之后
 * 那一整套一行不改地跑在新通道上，pin 校验也不会多出一个漏检点（与 native `UdpStreamSocket`
 * 同一个取舍）。
 *
 * **失败要分级**：会话层唯一能反馈给用户的就是那一行字，所以这里把"卡在哪一级"做成结构化字段
 * （[Stage]），而不是一句"连接失败"。分级的口径：
 *   * [Stage.Config]：没配置 STUN 服务器 —— 这不是网络问题，用户改配置就行；
 *   * [Stage.Stun]：映射拿不到（服务器不通/被拦/地址错）—— 打洞根本没开始；
 *   * [Stage.Punch]：映射拿到了但打不通（对称×对称、对端不支持、3 秒预算用尽）—— 中继才是出路；
 *   * [Stage.Tls]：洞打通了、但流上的 TLS 握手没成（由 [SessionClient] 上报）。
 *   UDP 上**没有独立的"流握手"**：出洞之后可靠流立刻可用，真正的握手就是 TLS 本身，
 *   所以这里不发明一个假的第四级。
 */
object P2pChannel {

    /** 打洞所需的全部输入。节点地址一律来自配置/信令，不在这里写死任何 IP。 */
    data class Offer(
        /** 依次要试的 STUN 目标（见 [StunTargets.candidates]）：每项 500ms，失败换下一个。 */
        val stunTargets: List<PunchAddress>,
        /** 手工第二目标（自建 STUN 只开一个端口时用）；null = 按 OTHER-ADDRESS / port+1。 */
        val secondTarget: String? = null,
        val peerObserved: PunchAddress,
        val peerLocal: PunchAddress,
        val peerSupports: Boolean,
        val peerMapping: NatMapping,
        /** 本端映射行为（由 [StunProbe] 在打洞前测出）；`Unknown` = 没测到。 */
        val localMapping: NatMapping,
        /** 打洞票据（由主控端生成，被控端从 offer 回填，两端必须一致）。 */
        val ticket: Long,
        /** 用于"UDP 是否更快"的对照基线（信令 RTT / 上一场会话的路径 RTT）；null = 没有基线。 */
        val baselineRttMs: Long? = null,
        val punchTimeoutMs: Long = 3000,
        /** 每个 STUN 候选的预算（Captain：500ms）。 */
        val stunTimeoutMs: Int = 500,
        /** 成功的 stun= 后面跟 (config)/(default) 时要对照的信令主机。 */
        val signalingHost: String = "",
        /**
         * STUN 探测之后、打洞之前的回调：**本端公网映射只有这一刻才知道**，而要交换它必须
         * 先把本端 endpoint 报给信令服务器、再等对端的那一份。返回 null = 交换失败（调用方
         * 会在 [Outcome.Unavailable] 的 reason 里说明），返回 peer 才继续打洞。
         */
        val onProbed: ((StunProbeResult) -> PunchPeer?)? = null,
    )

    enum class Stage { Config, Stun, Punch, Tls }

    sealed class Outcome {
        /** [socket] 已经可以交给会话 TLS；[line] 是面板/日志那一行。 */
        class Punched(
            val socket: Socket,
            val peer: PunchAddress,
            val rttMs: Long,
            val stun: StunProbeResult,
            val punch: PunchStats,
            val comparison: PathSpeed.Verdict,
            val line: String,
        ) : Outcome()

        /**
         * [code] 是**稳定**的机器可读原因（`stun_unreachable` / `punch_symmetric` / …），
         * [reason] 是人读的那一句。分两级是因为面板上只有一行字，而脚本/排查要靠稳定的词：
         * 用户说"打洞不行"时，日志里 `reason=stun_unreachable` 与 `reason=punch_symmetric`
         * 指向完全不同的两件事（前者去开服务器 UDP 端口，后者只能走中继）。
         */
        class Unavailable(
            val stage: Stage,
            val code: String,
            val reason: String,
            val stun: StunProbeResult?,
            val punch: PunchStats?,
            val line: String,
        ) : Outcome()
    }

    /**
     * 试着走打洞。
     *
     * 全程使用**同一张** DatagramSocket：NAT 映射按 socket 算，STUN 探测换一张 socket
     * 就等于换了一个公网端口，打洞的目标地址随即失效。
     */
    fun attempt(
        offer: Offer,
        openIo: () -> UdpIo = { UdpIo.SocketIo(DatagramSocket()) },
        /**
         * 单调毫秒时钟。**必须与这张 io 是同一个时间源**：状态机超时/退避全按它算，
         * 而假传输用假时钟；两把时钟混用会让"3 秒预算"在单测里变成 1 毫秒。
         */
        nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
        txid: (() -> ByteArray)? = null,
    ): Outcome {
        if (offer.stunTargets.none { it.valid }) {
            return Outcome.Unavailable(
                Stage.Config, "stun_not_configured",
                "没有可用的 STUN 候选（列表为空或全部非法）",
                null, null,
                "path=udp_fallback stage=config reason=stun_not_configured stun=none",
            )
        }
        val io = openIo()
        var keepOpen = false
        try {
            val chain = StunProbe.probeChain(
                io = io,
                targets = offer.stunTargets,
                timeoutMs = offer.stunTimeoutMs,
                nowMs = nowMs,
                txid = txid ?: { ByteArray(Stun.TXID_BYTES).also { bytes ->
                    java.security.SecureRandom().nextBytes(bytes)
                } },
            )
            val stun = chain.result
            val stunLine = chain.describe(offer.signalingHost)
            if (!stun.ok) {
                return Outcome.Unavailable(
                    Stage.Stun, "stun_unreachable", stun.detail, stun, null,
                    "path=udp_fallback stage=stun reason=stun_unreachable $stunLine" +
                        " detail=\"${sanitize(stun.detail)}\"",
                )
            }
            // 用测到的本端映射行为（Offer 里给的是打洞前的估计；STUN 刚刚给的是实测）。
            val localMapping = if (stun.mapping != NatMapping.Unknown) stun.mapping else offer.localMapping
            // 互换端点：本端实测的公网映射此刻才有值，对端的那一份要从交换里拿。
            val peer = offer.onProbed?.invoke(stun)
                ?: PunchPeer(offer.peerObserved, offer.peerLocal, offer.peerSupports, offer.peerMapping)
            val punch = PunchLoop(
                io = io,
                peer = peer,
                ticket = offer.ticket,
                config = PunchConfig(timeoutMs = offer.punchTimeoutMs, localMapping = localMapping),
                nowMs = nowMs,
            )
            val state = punch.run()
            if (state != PunchState.Punched) {
                val peer = punch.currentTargets.joinToString(",") { it.text() }
                val code = when (punch.currentFailure) {
                    PunchFailure.SymmetricToSymmetric -> "punch_symmetric"
                    PunchFailure.PeerUnsupported -> "punch_peer_unsupported"
                    PunchFailure.NoPeerAddress -> "punch_peer_no_address"
                    PunchFailure.Timeout -> "punch_timeout"
                    PunchFailure.None -> "punch_unknown"
                }
                return Outcome.Unavailable(
                    Stage.Punch, code, punch.reason, stun, punch.stats,
                    "path=udp_fallback stage=punch reason=$code local=${localMapping.name}" +
                        " peer=${peer.ifEmpty { "none" }} detail=\"${sanitize(punch.reason)}\"",
                )
            }
            val stream = UdpStream(
                io = io,
                peer = punch.currentTargets.firstOrNull() ?: offer.peerObserved,
                ticket = offer.ticket,
                // 初值 RTO 由**这条路径自己量到的 RTT** 推（裁决 1）：打洞是唯一知道 RTT 的一层。
                config = UdpStreamConfig(rtoMs = punch.initialRtoMs),
                nowMs = nowMs,
            )
            val punchedSocket = P2pSocket(stream)
            keepOpen = true
            val comparison = PathSpeed.verdict(punch.stats.rttMs, offer.baselineRttMs)
            val line = "path=udp_punched rtt=${punch.stats.rttMs}ms $stunLine" +
                " srflx=${stun.mapped?.host}:${stun.mapped?.port}" +
                " mapping=${localMapping.name} rto=${punch.initialRtoMs}ms" +
                (if (comparison.line.isNullOrBlank()) "" else " ${comparison.line}")
            return Outcome.Punched(
                punchedSocket, stream.currentPeer, punch.stats.rttMs, stun, punch.stats, comparison, line,
            )
        } finally {
            if (!keepOpen) {
                try { io.close() } catch (_: IOException) { }
            }
        }
    }

    /** 一行字里不许出现换行/等号两侧的杂乱空白（面板是一行文本）。 */
    private fun sanitize(text: String): String = text.replace('\n', ' ').replace("\r", " ").trim()
}

/**
 * "走了 UDP 是不是真的更快"的自检（Captain 要求）。
 *
 * 为什么必须有它：`path=udp_punched` 只证明"UDP 通了"，**不证明它更快**。5G 上打洞成功却比
 * 中继更慢是可能的（路径绕远、NAT 设备限速），那是要退回中继的情况。所以把两个 RTT 放在
 * 同一个判据里比较，并把结论写进那一行字 —— 用户反馈时能直接说"UDP 37ms / 中继 890ms"。
 */
object PathSpeed {

    data class Verdict(
        /** null = 没有基线，无法比较（不许在这种情况下声称更快）。 */
        val faster: Boolean?,
        /** 基线 / UDP；null = 无法比较。 */
        val gainX: Double?,
        val line: String?,
    )

    fun verdict(udpRttMs: Long, baselineRttMs: Long?): Verdict {
        if (baselineRttMs == null || baselineRttMs <= 0) {
            return Verdict(null, null, null)
        }
        if (udpRttMs <= 0) {
            return Verdict(null, null, "udp_rtt=unknown baseline=${baselineRttMs}ms")
        }
        val gain = baselineRttMs.toDouble() / udpRttMs.toDouble()
        return Verdict(
            faster = udpRttMs < baselineRttMs,
            gainX = gain,
            line = "udp_rtt=${udpRttMs}ms baseline=${baselineRttMs}ms gain=${"%.1f".format(gain)}x" +
                (if (udpRttMs < baselineRttMs) "" else " 注意:UDP 没有更快"),
        )
    }
}

/**
 * 把可靠流包装成 `java.net.Socket`，好让会话 TLS 一字不改地跑在上面。
 *
 * 只实现 TLS 真正用到的那几个方法：输入/输出流、读超时、关闭与连接状态。TCP 特有的东西
 * （Nagle、接收窗、SO_TIMEOUT 的半关语义）在这里没有对应物 —— 可靠流自己负责重传与有序，
 * 所以 [setTcpNoDelay] 之类的调用是空操作，而不是抛异常（会话层会调用它们）。
 */
class P2pSocket(
    private val stream: UdpStream,
    private val peerAddress: PunchAddress = stream.currentPeer,
) : Socket() {
    private var closedFlag = false
    private var readTimeoutMs = 5000

    private val input: InputStream = object : InputStream() {
        override fun read(): Int {
            val chunk = chunk() ?: return -1
            pending = chunk
            pendingOffset = 0
            return nextByte()
        }

        override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
            if (length == 0) return 0
            if (pendingOffset >= pending.size) {
                pending = chunk() ?: return -1
                pendingOffset = 0
            }
            val count = minOf(length, pending.size - pendingOffset)
            System.arraycopy(pending, pendingOffset, buffer, offset, count)
            pendingOffset += count
            return count
        }

        override fun available(): Int = pending.size - pendingOffset

        private var pending = ByteArray(0)
        private var pendingOffset = 0

        private fun nextByte(): Int {
            if (pendingOffset >= pending.size) return -1
            return pending[pendingOffset++].toInt() and 0xFF
        }

        private fun chunk(): ByteArray? = if (closedFlag) null else stream.readWithTimeout(readTimeoutMs.toLong())
    }

    private val output: OutputStream = object : OutputStream() {
        override fun write(b: Int) = write(byteArrayOf(b.toByte()), 0, 1)

        override fun write(buffer: ByteArray, offset: Int, length: Int) {
            if (closedFlag) throw IOException("P2P 流已关闭")
            var written = 0
            while (written < length) {
                val slice = buffer.copyOfRange(offset + written, offset + length)
                val accepted = stream.write(slice)
                if (accepted <= 0) {
                    // 缓冲满：推进一次把在途片发出去，再重试（UDP 上没有"写阻塞"，只有缓冲满）。
                    stream.pump()
                    if (stream.write(slice) <= 0) throw IOException("P2P 发送缓冲满")
                    written += slice.size
                    continue
                }
                written += accepted
                stream.pump(0)
            }
        }
    }

    override fun getInputStream(): InputStream = input

    override fun getOutputStream(): OutputStream = output

    override fun close() {
        if (closedFlag) return
        closedFlag = true
        stream.close()
    }

    override fun isClosed(): Boolean = closedFlag

    override fun isConnected(): Boolean = !closedFlag

    override fun getSoTimeout(): Int = readTimeoutMs

    override fun setSoTimeout(timeout: Int) {
        readTimeoutMs = if (timeout <= 0) Int.MAX_VALUE else timeout
    }

    override fun getRemoteSocketAddress(): SocketAddress =
        InetSocketAddress(InetAddress.getByName(peerAddress.host), peerAddress.port)

    override fun getInetAddress(): InetAddress = InetAddress.getByName(peerAddress.host)

    override fun getPort(): Int = peerAddress.port

    override fun isInputShutdown(): Boolean = closedFlag

    override fun isOutputShutdown(): Boolean = closedFlag

    override fun setTcpNoDelay(on: Boolean) = Unit

    override fun setKeepAlive(on: Boolean) = Unit

    override fun setSendBufferSize(size: Int) = Unit

    override fun setReceiveBufferSize(size: Int) = Unit

    override fun toString(): String = "P2pSocket(${peerAddress.text()})"
}
