package com.nycdesk.app.net

/**
 * UDP 打洞状态机（NYCD-158）：与 native 的 `UdpPuncher`（`native/common/src/transport/udp_punch.cpp`）
 * **同一套判据、同一份线上格式**（`P2pWire.encodePunchDatagram`，16 字节：`NYCP`|ver|kind|token|ticket）。
 *
 * 为什么不是"往对端地址发几个包"：NAPT 的三种行为让单发包在多数真实网络里不成立。
 *   * 锥型 ↔ 锥型：两侧都被对方打出一个洞，包能过 —— 这是要打成的目标；
 *   * 一端锥型、一端端口相关型：锥型那端会先收到一条来自"没见过的地址"的探测（peer-reflexive），
 *     必须把它加进目标并在上面回 ack，否则对称那一端永远等不到回包；
 *   * 两端都端口相关型：对端看到的端口与它发包用的映射必然不同，**打洞概率为零**。
 *     这种情况在构造时就判死 —— 再打 3 秒只是把回退推后 3 秒（Captain 裁决 4 的直接要求）。
 *
 * 「双向成立」是**按地址**判的，且只认同一个地址上的两向证据（COL-243）：该地址发过探测给
 * 我们（它进得来），我们打给它的探测也被它 ack 过 ≥ [ACKS_FOR_PUNCHED] 条（我们出得去）。
 * 不能用两个全局布尔 —— 那会把「探测来自 A、ack 来自 B」拼成一次成功，而交给可靠流的地址是
 * A，于是后面一整段字节都发往一个从没回过我们的地址（现场：`path=udp_punched` 之后会话
 * TLS 一条记录都到不了）。
 *
 * 非阻塞：`step()` 推进一次，时间由注入的 [nowMs] 给 —— 单测用假时钟确定性驱动，
 * 生产用真时间 + `recvPollSliceMs` 收包切片。
 */
class PunchLoop(
    private val io: UdpIo,
    peer: PunchPeer,
    private val ticket: Long,
    private val config: PunchConfig = PunchConfig(),
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
) {
    // 一个候选地址的两向证据（见类注释）。计数按地址分开记，不是一个全局布尔。
    private class Hop(val addr: PunchAddress) {
        var probesReceived = 0
        var acksReceived = 0
    }

    private val hops = mutableListOf<Hop>()
    private val deadlineMs = nowMs() + config.timeoutMs
    private var state = PunchState.Probing
    private var failure = PunchFailure.None
    private var failureReason = ""
    private var punchedPeerAddress: PunchAddress? = null
    private var rounds = 0
    private var lastProbeMs = 0L
    private var rttMs = 0L
    private var rttSamples = 0
    private var probesSent = 0
    private var probesReceived = 0
    private var acksSent = 0
    private var acksReceived = 0
    private var peerReflexive = 0
    private var dropped = 0

    /** 每个 token 的发出时刻（大小与 native 的 `kTokenHistory` 同口径：16 轮环形历史）。 */
    private val tokenSentMs = LongArray(TOKEN_HISTORY) { 0L }
    private val tokenValid = BooleanArray(TOKEN_HISTORY) { false }

    init {
        if (peer.observed.valid) hops += Hop(peer.observed)
        if (peer.local.valid && peer.local != peer.observed) hops += Hop(peer.local)
        // 判死优先于任何发包（顺序与 native 构造器一致，理由见类注释第三支）。
        if (config.localMapping == NatMapping.AddressPortDependent &&
            peer.mapping == NatMapping.AddressPortDependent
        ) {
            fail(PunchFailure.SymmetricToSymmetric)
        } else if (!peer.supports) {
            fail(PunchFailure.PeerUnsupported)
        } else if (hops.isEmpty()) {
            fail(PunchFailure.NoPeerAddress)
        }
    }

    val currentState: PunchState get() = state

    val currentFailure: PunchFailure get() = failure

    /** 人读原因：失败时给用户看的就是这一句（含可复现的数字），不许概括成"连接超时"。 */
    val reason: String
        get() = when (state) {
            PunchState.Punched ->
                "打洞成功 peer=${punchedPeerAddress?.text()} rounds=$rounds probe_tx=$probesSent " +
                    "probe_rx=$probesReceived ack_rx=$acksReceived rtt=${rttMs}ms"
            PunchState.Failed -> failureReason
            PunchState.Probing -> "打洞进行中"
        }

    val stats: PunchStats
        get() = PunchStats(
            probesSent, probesReceived, acksSent, acksReceived, peerReflexive, dropped,
            rttMs, rttSamples, rounds,
        )

    /** 已学到的对端地址（含 peer-reflexive），诊断用。 */
    val currentTargets: List<PunchAddress> get() = hops.map { it.addr }

    /**
     * 真正打通的那个地址（两向都成立的 hop）。**可靠流必须用它作为首包目的地** ——
     * 用它以外的地址（例如第一个候选的 srflx）就是 COL-243：探测通、字节全发进死地址。
     */
    val punchedPeer: PunchAddress? get() = punchedPeerAddress

    /**
     * 交给可靠流的初始 RTO：由**这条路径自己量到的 RTT** 推（裁决 1）。
     *
     * 放在这里而不是各调用点：打洞是唯一知道 RTT 的一层，调用方再抄一份就成了第二份事实源
     * （native `TakeStream` 同一条理由）。
     */
    val initialRtoMs: Int get() = deriveInitialRtoMs(rttMs)

    /**
     * 推进一次。[waitMs] > 0 时允许阻塞等一条数据报（生产用收包切片，单测传 0）。
     */
    fun step(waitMs: Int = 0): PunchState {
        if (state != PunchState.Probing) return state
        val now = nowMs()
        if (now >= deadlineMs) {
            fail(PunchFailure.Timeout)
            return state
        }
        // 每步最多读若干条：一条读不到就停，别把这一轮的时间全花在收包上（发包要按间隔来）。
        for (index in 0 until MAX_DATAGRAMS_PER_STEP) {
            val got = io.receive(if (index == 0) waitMs else 0) ?: break
            handle(got, now)
            if (state == PunchState.Punched) return state
        }
        if (lastProbeMs == 0L || now - lastProbeMs >= config.probeIntervalMs) {
            sendProbes(now)
        }
        // 双向成立：**同一个地址**发过探测给我们，我们也收到过它至少 ACKS_FOR_PUNCHED 条 ack。
        // 只用这个地址：它就是接下来整段字节的目的地。
        usableHop()?.let { hop ->
            punchedPeerAddress = hop.addr
            state = PunchState.Punched
        }
        return state
    }

    /**
     * 反复 step 直到打通/判死。
     *
     * 每步按 [PunchConfig.recvPollSliceMs] 等一条数据报：这一等是**时间前进的唯一来源**
     * （同 native `RunPunch` 的 20ms 切片）——若传 0，状态机在假/真时钟下都不会越过 deadline，
     * 只会空转到步数上限。
     */
    fun run(maxSteps: Int = 4096): PunchState {
        var steps = 0
        while (state == PunchState.Probing && steps < maxSteps) {
            step(config.recvPollSliceMs.toInt())
            steps += 1
        }
        return state
    }

    private fun sendProbes(now: Long) {
        lastProbeMs = if (now == 0L) 1L else now // 0 是"还没发过"的哨兵，撞上就挪一毫秒
        rounds += 1
        val token = rounds
        val slot = token % TOKEN_HISTORY
        tokenSentMs[slot] = lastProbeMs
        tokenValid[slot] = true
        for (hop in hops.toList()) {
            sendDatagram(hop.addr, P2pWire.PUNCH_KIND_PROBE, token)
            probesSent += 1
        }
    }

    private fun sendDatagram(to: PunchAddress, kind: Int, token: Int) {
        io.send(P2pWire.encodePunchDatagram(kind, token and 0xFFFF, ticket), to.host, to.port)
    }

    private fun handle(datagram: UdpIo.Datagram, now: Long) {
        // 票不对、版本不对、不是本协议一律丢弃：别的会话的探测、扫描器、上一次打洞的残留。
        val punch = P2pWire.decodePunchDatagram(datagram.bytes, expectedTicket = ticket)
        if (punch == null) {
            dropped += 1
            return
        }
        val from = PunchAddress(datagram.host, datagram.port)
        when (punch.kind) {
            P2pWire.PUNCH_KIND_PROBE -> {
                probesReceived += 1
                // 来自意料之外的地址（对端是端口相关型 NAT）：加进目标并在上面回 ack ——
                // 这条路径已经由对端主动建立，是唯一回得去的路。
                if (from.valid && hopOf(from) == null && hops.size < config.maxTargets) {
                    hops += Hop(from)
                    peerReflexive += 1
                }
                hopOf(from)?.let { it.probesReceived += 1 }
                // ack 原样回带 token：对端据此得到一条真实 RTT 样本。
                sendDatagram(from, P2pWire.PUNCH_KIND_ACK, punch.token)
                acksSent += 1
            }
            P2pWire.PUNCH_KIND_ACK -> {
                acksReceived += 1
                noteRttSample(punch.token, now)
                // ack 也必须来自我们对得上的地址：打向空闲端口得到的 ICMP/杂包不许算成功。
                hopOf(from)?.let { it.acksReceived += 1 }
            }
            else -> dropped += 1
        }
    }

    /**
     * 一条 RTT 样本：token 对得上我们**这一轮**才记（环形历史里更早的同位 token 会被覆盖）。
     * EWMA 与 TCP 的 srtt 同口径（1/8 权重）：单次尖峰不该改写下一条流的初值。
     */
    private fun noteRttSample(token: Int, now: Long) {
        val slot = token % TOKEN_HISTORY
        if (!tokenValid[slot] || now < tokenSentMs[slot]) return
        val sample = now - tokenSentMs[slot]
        rttSamples += 1
        rttMs = if (rttMs == 0L) sample else (rttMs * 7 + sample) / 8
    }

    private fun fail(reason: PunchFailure) {
        state = PunchState.Failed
        failure = reason
        failureReason = when (reason) {
            PunchFailure.PeerUnsupported -> "对端不支持 UDP 打洞（supports=false）：直接走回退路径"
            PunchFailure.NoPeerAddress ->
                "对端没有可用地址（srflx 与本机端口都为空）：对端多半没有 STUN 结果，走回退路径"
            PunchFailure.SymmetricToSymmetric ->
                "两端都是端口相关型 NAT（对称型）：对端看到的端口与它发包用的映射必然不同，打洞无解，直接走中继"
            PunchFailure.Timeout ->
                "打洞超时 ${config.timeoutMs}ms：$rounds 轮探测、目标 ${hops.size} 个、" +
                    "收到 $probesReceived 个探测 / $acksReceived 个 ack —— 两侧之外的路径被 NAT 过滤掉了"
            PunchFailure.None -> ""
        }
    }

    private fun hopOf(addr: PunchAddress): Hop? = hops.firstOrNull { it.addr == addr }

    /** 第一个"两向都成立"的地址；没有就返回 null（继续打，别拿半条证据宣布成功）。 */
    private fun usableHop(): Hop? =
        hops.firstOrNull { it.probesReceived > 0 && it.acksReceived >= ACKS_FOR_PUNCHED }

    companion object {
        private const val MAX_DATAGRAMS_PER_STEP = 8
        private const val TOKEN_HISTORY = 16

        /**
         * 判定"打得通"需要的 ack 条数（同一个地址），与 native `kAcksForPunched` 同值。
         * 1 条只证明**一个数据报**过了 NAT：对端换映射前残留的旧 ack 也能给出一条。
         * 2 条意味着至少两轮（路程 150ms）双向都成立，代价上限是一轮探测间隔。
         */
        private const val ACKS_FOR_PUNCHED = 2
    }
}

/** 一个 UDP 地址（srflx、对端自报的本机端口、peer-reflexive 学到的）。与 native `UdpAddress` 同一种取舍。 */
data class PunchAddress(val host: String, val port: Int) {
    val valid: Boolean get() = host.isNotBlank() && port in 1..65535

    fun text(): String = "$host:$port"
}

/** 对端参与打洞的全部事实（来自 `signaling.punch_offer` 的 PunchEndpoint）。 */
data class PunchPeer(
    /** 对端观测到的公网映射（STUN 给的 srflx）。 */
    val observed: PunchAddress,
    /** 对端自报的本机地址（同网段/同机时只有这条路能通）。 */
    val local: PunchAddress,
    val supports: Boolean,
    val mapping: NatMapping,
)

data class PunchConfig(
    /** 总预算：3 秒是硬要求，超过就必须回退，不许静默死等。 */
    val timeoutMs: Long = 3000,
    /**
     * 探测间隔。150ms → 20 轮，够穿过"两端发包时刻相位不同"的窗口；
     * 再短会把自己的 NAT 打出限速，再长则第一轮丢包就吃掉大半预算。
     */
    val probeIntervalMs: Long = 150,
    /** 一次发包最多打几个目标（observed + local + 学到的 peer-reflexive）。 */
    val maxTargets: Int = 4,
    /** 本端 NAT 的映射行为（由 [StunProbe] 测出来）。 */
    val localMapping: NatMapping = NatMapping.Unknown,
    /**
     * 单次收包等待的上限（毫秒）。它同时决定"打洞循环能多快拿回控制权"与"时间每次前进多少"，
     * 与 native `UdpStreamConfig::recv_poll_slice_ms` 同值。
     */
    val recvPollSliceMs: Long = 20,
)

enum class PunchState { Probing, Punched, Failed }

enum class PunchFailure { None, PeerUnsupported, NoPeerAddress, SymmetricToSymmetric, Timeout }

data class PunchStats(
    val probesSent: Int = 0,
    val probesReceived: Int = 0,
    val acksSent: Int = 0,
    val acksReceived: Int = 0,
    val peerReflexiveTargets: Int = 0,
    val datagramsDropped: Int = 0,
    /** 打洞阶段量到的对端 RTT（EWMA，毫秒；0 = 一条样本都没有）。 */
    val rttMs: Long = 0,
    val rttSamples: Int = 0,
    val rounds: Int = 0,
)

/** 可靠流初始 RTO 的地板与天花板（与 native `udp_stream.hpp` 的常量同值）。 */
const val UDP_STREAM_RTO_FLOOR_MS = 150
const val UDP_STREAM_RTO_CAP_MS = 2000

/**
 * 由实测 RTT 推可靠流的初始 RTO：`rtt × 2`，夹在 [150, 2000]；没有样本时落到地板。
 *
 * 为什么必须由 RTT 推而不是钉一个定值：远端链路实测 STUN RTT 就有 237–245ms，
 * 定值 200ms 会让每一片都超时重传一遍（重复片、无谓的拥塞退让）；反过来钉 2s
 * 又会让一次丢包卡住 2 秒。与 native `DeriveInitialRtoMs` 同一条公式。
 */
fun deriveInitialRtoMs(rttMs: Long): Int {
    if (rttMs <= 0L) return UDP_STREAM_RTO_FLOOR_MS
    val doubled = rttMs * 2
    return when {
        doubled < UDP_STREAM_RTO_FLOOR_MS -> UDP_STREAM_RTO_FLOOR_MS
        doubled > UDP_STREAM_RTO_CAP_MS -> UDP_STREAM_RTO_CAP_MS
        else -> doubled.toInt()
    }
}
