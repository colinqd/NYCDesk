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
 *   * [Stage.Stun]：映射拿不到（服务器不通/被拦/地址错）。**它不再等于"打洞没开始"**：
 *     端点交换与打洞仍会跑（NYCD-166），只有"交换也没给出可打的对端地址"时才在这里判死；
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
         * 本端的内网 IPv4（NYCD-166）。打洞端点里的 `local_addr` 就是它，端口由
         * [P2pChannel] 从刚开的 socket 取 —— 同网段对端靠这一项先出手，跨 NAT 时对端
         * 也会先往这里打一轮；空 = 拿不到内网地址（例如只有蜂窝网口），不拿本端回环冒充。
         */
        val selfLocalHost: String = "",
        /**
         * 本端端点已经可以交出去（STUN **之前**）的回调（NYCD-166）。
         *
         * 只发不等：让对端立刻开始它自己的 STUN，两端的探测并行。对端的候选链在真机上
         * 可能各要 2~3 秒；等探测完才提交，主控端"等对端 offer"的 3 秒会被对端的探测时长
         * 吃光（本机实测：宿主 `打洞超时 3000ms、收到 0 个探测`、主控端 `punch_offer 超时`）。
         * 探测完 [onProbed] 会再用带映射的那一份覆盖提交。
         */
        val onLocalReady: ((PunchAddress?) -> Unit)? = null,
        /**
         * STUN 探测之后、打洞之前的回调：本端端点（观测映射 + 内网候选）必须在这**一刻**
         * 交给信令服务器，再从交换里拿对端的那一份。第二个参数是本端内网 `ip:port`，
         * null = 不知道。
         *
         * **STUN 失败时也会调用**（NYCD-166）：拿不到映射不等于不能打洞 —— 同网段这条
         * 路只需要内网候选，跨 NAT 时先出手的一侧会被对端从包里学到映射。旧实现在
         * `!stun.ok` 处直接 return，于是真实会话里宿主一个 `punch_offer` 都没收到。
         * 返回 null = 交换失败（调用方会在 [Outcome.Unavailable] 的 reason 里说明），
         * 返回 peer 才继续打洞。
         */
        val onProbed: ((StunProbeResult, PunchAddress?) -> PunchPeer?)? = null,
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
            // 端点里的内网候选：端口来自刚开的这张 socket（NAT 映射按 socket 算）。
            val selfLocal = PunchAddress(offer.selfLocalHost, io.localPort() ?: 0)
            // 先交端点、再问 STUN：两端探测并行，否则对端从收到 offer 起只剩"我的探测
            // 时长"跑它自己那一轮（见 Offer.onLocalReady）。
            offer.onLocalReady?.invoke(selfLocal.takeIf { it.valid })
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
            // 用测到的本端映射行为（Offer 里给的是打洞前的估计；STUN 刚刚给的是实测）。
            val localMapping = if (stun.mapping != NatMapping.Unknown) stun.mapping else offer.localMapping
            val localText = stun.mapped?.let { "${it.host}:${it.port}" }
                ?: selfLocal.takeIf { it.valid }?.text() ?: "unknown"
            // 端点交换**不能**跟在 STUN 成功后面（NYCD-166）。STUN 只回答"公网看我是谁"；
            // 拿不到它时仍然要提交本端端点，否则对端连"有人要打洞"都不知道：
            //   * 同网段：本端的内网 ip:port 就是那条路，根本用不上公网映射；
            //   * 跨 NAT：先出手的一侧会在自己 NAT 上开一个洞，对端从包里学到映射
            //     （peer-reflexive）再回打 —— 双向都收到 probe 就打成了。
            // 现场（2026-12-07）：信令机 UDP 3478 没开 → STUN 全失败 → 旧代码在这里 return，
            // 宿主的 WaitPunchOffer 一个 offer 都没收到，3s 打洞预算从未开始。
            val exchanged = offer.onProbed?.invoke(stun, selfLocal.takeIf { it.valid })
            val peer = exchanged
                ?: PunchPeer(offer.peerObserved, offer.peerLocal, offer.peerSupports, offer.peerMapping)
            // 没有本端映射、交换也没给出一个可打的对端地址：这条腿真的没法开始。
            // 仍按 stage=stun 报 —— 根因是映射，用户要去放行 UDP 3478 或换 STUN。
            // （onProbed 为 null 的调用方不是在跑真会话，保持旧行为：STUN 不通就不发打洞包。）
            if (!stun.ok && (exchanged == null || !(peer.observed.valid || peer.local.valid))) {
                return Outcome.Unavailable(
                    Stage.Stun, "stun_unreachable", stun.detail, stun, null,
                    "path=udp_fallback stage=stun reason=stun_unreachable $stunLine" +
                        " detail=\"${sanitize(stun.detail)}\"",
                )
            }
            val punch = PunchLoop(
                io = io,
                peer = peer,
                ticket = offer.ticket,
                config = PunchConfig(timeoutMs = offer.punchTimeoutMs, localMapping = localMapping),
                nowMs = nowMs,
            )
            val state = punch.run()
            if (state != PunchState.Punched) {
                val peers = punch.currentTargets.joinToString(",") { it.text() }
                val code = when (punch.currentFailure) {
                    PunchFailure.SymmetricToSymmetric -> "punch_symmetric"
                    PunchFailure.PeerUnsupported -> "punch_peer_unsupported"
                    PunchFailure.NoPeerAddress -> "punch_peer_no_address"
                    PunchFailure.Timeout -> "punch_timeout"
                    PunchFailure.None -> "punch_unknown"
                }
                // STUN 没通时跑完的这轮打洞，根因仍是"没有映射"：stage/reason 保持 stun，
                // 打洞自己的结论附在 `punch=` 后面 —— 不许把配置/网络问题改写成"打洞超时"。
                val stateLine = if (stun.ok) {
                    "path=udp_fallback stage=punch reason=$code local=$localText"
                } else {
                    "path=udp_fallback stage=stun reason=stun_unreachable punch=$code local=$localText"
                }
                return Outcome.Unavailable(
                    if (stun.ok) Stage.Punch else Stage.Stun,
                    if (stun.ok) code else "stun_unreachable",
                    if (stun.ok) punch.reason else "${stun.detail}（打洞 $code）",
                    stun,
                    punch.stats,
                    "$stateLine peer=${peers.ifEmpty { "none" }} $stunLine" +
                        " detail=\"${sanitize(if (stun.ok) punch.reason else stun.detail)}\"",
                )
            }
            val stream = UdpStream(
                io = io,
                // 首包目的地只能是**两向都成立**的那个地址（COL-243）。以前取
                // `currentTargets.firstOrNull()`（= 第一个候选，通常是 srflx），于是现场出现了
                // 「打洞宣布成功之后，会话 TLS 一条记录都到不了对端」：探测是从本机地址打通的，
                // 字节却全发向那条从未回过我们的观测地址。
                peer = punch.punchedPeer ?: offer.peerObserved,
                ticket = offer.ticket,
                // 初值 RTO 由**这条路径自己量到的 RTT** 推（裁决 1）：打洞是唯一知道 RTT 的一层。
                config = UdpStreamConfig(rtoMs = punch.initialRtoMs),
                nowMs = nowMs,
            )
            val punchedSocket = P2pSocket(stream)
            keepOpen = true
            val comparison = PathSpeed.verdict(punch.stats.rttMs, offer.baselineRttMs)
            // 与宿主 `session_link=udp local=… remote=… rtt_ms=…` 同一组键（NYCD-166）：
            // 两端日志能直接对地址，不必再猜"打洞成功"是相对谁而言。
            val line = "path=udp_punched local=$localText remote=${stream.currentPeer.text()}" +
                " rtt_ms=${punch.stats.rttMs} $stunLine" +
                " srflx=${stun.mapped?.let { "${it.host}:${it.port}" } ?: "none"}" +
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
    /** 连续这么久一个字节都没收到就判链路已死（宿主心跳 3s × 3 次，与 native Channel 同口径）。 */
    private val silenceTimeoutMs: Long = 9_000,
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
) : Socket() {
    private var closedFlag = false
    private var readTimeoutMs = 5000
    private var lastRxMs = nowMs()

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

        private fun chunk(): ByteArray? {
            if (closedFlag) return null
            val data = stream.readWithTimeout(readTimeoutMs.toLong())
            if (data != null) {
                lastRxMs = nowMs()
                return data
            }
            // 超时不是 EOF：返回 null 会让 Conscrypt 把"这一拍没数据"当成对端关闭，
            // 空闲超过 readTimeoutMs 就误报断链。抛 SocketTimeoutException 交给上层按空轮询处理。
            // 但持续静默超过 silenceTimeoutMs 说明对端已经没了：UDP 没有 FIN，不主动判死就会
            // 永远停在"已连接"的冻屏上，读循环不死、自动重连也永远不会触发（NYCD-331）。
            if (nowMs() - lastRxMs >= silenceTimeoutMs) {
                throw IOException("P2P 链路静默超时（${silenceTimeoutMs}ms 无数据）")
            }
            throw java.net.SocketTimeoutException("P2P 读超时")
        }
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
                    val retry = stream.write(slice)
                    if (retry <= 0) throw IOException("P2P 发送缓冲满")
                    // 重试也可能只收下一部分：必须按实际收下的字节数推进，否则尾部字节被丢掉，
                    // 对端 TLS 记录 MAC 直接失败（NYCD-331）。
                    written += retry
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
