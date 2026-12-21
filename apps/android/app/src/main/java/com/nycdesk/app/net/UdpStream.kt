package com.nycdesk.app.net

/**
 * 可靠有序字节流，跑在打过洞的 UDP 上（NYCD-158）。与 native `UdpStreamSocket`
 * （`native/common/src/transport/udp_stream.cpp`）同一套判据、同一份 20 字节头
 * （`P2pWire.encodeStreamHeader`，大端）。
 *
 * 为什么 Android 侧也要有它：会话下一层是 TLS（pin 校验、SRP、防重放全部是"字节流上的协议"）。
 * 把这一层做成**字节流**，TLS 那一整套一行都不用改，pin 校验也不会多出一个漏检点。
 *
 * 三件事是本层独有的：
 *   1. **分片**：一条 1 KiB 的 TLS 记录切成 ≤ mtu-20 的片，每片一个 32 位序号（重传沿用原序号）；
 *   2. **确认**：累计 ack + 32 位 SACK 位图 —— 丢中间一片不会逼对端重发后面全部；
 *   3. **重传与退避**：RTO 指数退避（超时把窗口降到 1 片、阈值减半，TCP Reno 同口径），
 *      三个重复确认触发快速重传。
 *
 * 头里的 ticket 是**票据挡板**：UDP 端口没有连接状态，上一场会话迟到的重传会被新会话当成
 * 合法序号；ticket 不匹配一律丢弃。
 *
 * 纯 Kotlin + 注入时钟：[UdpIo] 收发、`nowMs` 给时间，所以单测能把"时间真的前进了才会触发"
 * 这件事钉死（RTO 退避、SACK 确认、窗口推进各一条）。
 */
class UdpStream(
    private val io: UdpIo,
    private var peer: PunchAddress,
    private val ticket: Long,
    private val config: UdpStreamConfig = UdpStreamConfig(),
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
) {
    /**
     * 所有状态的互斥锁（F7）。
     *
     * 为什么必须有：这条流被**两条线程**同时用 —— 会话读循环（`readWithTimeout` → `pump`）与
     * 写路径（`write` → `pump`）。`inflight` 是 TreeMap：ack 路径边迭代边删（`iterator.remove()`），
     * 发送路径同时往里插，于是 2026-12-21 现场 `.7` 首连走 `session.start link=udp` 后立刻
     * `session read loop died: ConcurrentModificationException`（栈顶 `handleAck`），读循环死 →
     * 宿主 `serve_session_end` → 用户看到「会话断开」。直连走 TCP，没有这一层，所以不受影响。
     *
     * 收包（`io.receive`）**在锁外**：它可能阻塞一个切片（20ms），拿着锁等会把另一条线程一起
     * 卡住。`DatagramSocket.receive` 本身允许两条线程同时调（谁先拿到包谁处理，都在锁内落地）。
     */
    private val lock = Any()

    private val txBuffer = ArrayList<Byte>(1024)
    private var txOffset = 0
    private val inflight = sortedMapOf<Long, SentSegment>()
    private var nextSeq = 0L
    private var sendBase = 0L
    private var lastPeerAck = 0L
    private var duplicateAcks = 0
    private var cwnd = INITIAL_CWND
    private var ssthresh = INITIAL_SSTHRESH
    private var rtoMs = config.rtoMs.toLong()
    private var recvNext = 0L
    private var ackPending = false
    private val ooo = sortedMapOf<Long, ByteArray>()
    private val rxBytes = ArrayList<Byte>(1024)
    // 关闭标志在锁外也会被读（`pump` 的早退、`readWithTimeout` 的循环条件）：不加 @Volatile
    // 时读线程可能一直看不到 `close()` 写下的 true，于是收工条件永远不成立（F7 同一类问题）。
    @Volatile
    private var closed = false

    private var segmentsSent = 0L
    private var segmentsRetransmitted = 0L
    private var segmentsReceived = 0L
    private var duplicatesDropped = 0L
    private var outOfOrderBuffered = 0L
    private var foreignDatagrams = 0L
    private var bytesSent = 0L
    private var bytesReceived = 0L
    private var rtoFires = 0L
    private var fastRetransmits = 0L

    private class SentSegment(val data: ByteArray, var lastSentMs: Long, var acked: Boolean = false)

    val currentPeer: PunchAddress get() = synchronized(lock) { peer }

    val currentRtoMs: Long get() = synchronized(lock) { rtoMs }

    val windowSegments: Int get() = synchronized(lock) { cwnd.toInt() }

    val stats: UdpStreamStats
        get() = synchronized(lock) {
            UdpStreamStats(
                segmentsSent, segmentsRetransmitted, segmentsReceived, duplicatesDropped,
                outOfOrderBuffered, foreignDatagrams, bytesSent, bytesReceived, rtoFires,
                // 未确认 = 还没被（累计或 SACK）确认的片；被 SACK 标过的片仍占序号但已经确认过，
                // 算进"在途"会让调用方以为窗口还满着（那是 native 同一条判据）。
                fastRetransmits, cwnd.toInt(), rtoMs, recvNext, inflight.values.count { !it.acked },
            )
        }

    /**
     * 收下要发的字节，返回**实际收下**多少（缓冲满 = 少于 [data].size，调用方稍后重发，
     * 不是链路故障）。
     */
    fun write(data: ByteArray): Int = synchronized(lock) {
        if (closed) return 0
        compactTxBuffer()
        val queued = txBuffer.size - txOffset
        val space = (config.txBufferLimitBytes - queued).coerceAtLeast(0)
        val accepted = minOf(space, data.size)
        for (index in 0 until accepted) txBuffer.add(data[index])
        // 只发不收：收包归读线程（见 [lock]）。写路径以前调 pump(0) 会顺手收包，
        // 那正是两条线程同时改 inflight 的入口之一。
        val now = nowMs()
        maybeRetransmit(now)
        sendSegments(now)
        accepted
    }

    /** 取走已按序到达的字节；没有就返回 null。 */
    fun read(): ByteArray? = synchronized(lock) {
        if (closed) return null
        if (rxBytes.isEmpty()) return null
        val out = ByteArray(rxBytes.size) { rxBytes[it] }
        rxBytes.clear()
        out
    }

    /** 关掉这条流（不再收发）。 */
    fun close() = synchronized(lock) {
        closed = true
        inflight.clear()
    }

    /**
     * 推进一次：先收包（最多 [UdpStreamConfig.maxDatagramsPerPump] 条），再发 ack、重传、
     * 发新片。[waitMs] > 0 时第一次收包允许阻塞，这是**时间前进的唯一来源**。
     */
    fun pump(waitMs: Int = config.recvPollSliceMs) {
        if (closed) return
        // 收包在锁外（见 [lock]）：这一等可能长达一个切片，拿着锁会把写路径一起卡住。
        val batch = ArrayList<UdpIo.Datagram>(config.maxDatagramsPerPump)
        for (index in 0 until config.maxDatagramsPerPump) {
            val got = io.receive(if (index == 0) waitMs else 0) ?: break
            batch.add(got)
        }
        val now = nowMs()
        synchronized(lock) {
            if (closed) return
            for (datagram in batch) handle(datagram, now)
            sendAckIfPending(now)
            maybeRetransmit(now)
            sendSegments(now)
            rxBytes.trimToSize()
        }
    }

    /** 一直推进直到能读到字节或超过 [timeoutMs]（生产读路径用它）。 */
    fun readWithTimeout(timeoutMs: Long): ByteArray? {
        val deadline = nowMs() + timeoutMs
        while (true) {
            pump(config.recvPollSliceMs)
            read()?.let { return it }
            if (nowMs() >= deadline || closed) return null
        }
    }

    private fun handle(datagram: UdpIo.Datagram, now: Long) {
        val header = P2pWire.decodeStreamHeader(datagram.bytes)
        if (header == null || header.ticket != ticket) {
            foreignDatagrams += 1
            return
        }
        segmentsReceived += 1
        // 对端从我们没打过的地址发来（NAT 重映射）：以收到的那条为准，否则回包永远打不回去。
        peer = PunchAddress(datagram.host, datagram.port)
        handleAck(now, header.ack, header.ackBits)

        val payloadStart = P2pWire.STREAM_HEADER_BYTES
        val payloadSize = datagram.length - payloadStart
        // 纯确认包（零载荷）**不占序号**：发包侧的确认走 seq=0，若按序号记，一条确认包会被当成
        // "seq 0 的空片"，recvNext 从 0 跳到 1，对端真正的第一片随后被判成重复丢掉 ——
        // 字节流从此少一片且不报错（TLS 上表现为握手解不出来）。这就是 NYCD-158 的根因修复。
        if (payloadSize <= 0) return

        val seq = header.seq
        val payload = datagram.bytes.copyOfRange(payloadStart, payloadStart + payloadSize)
        when {
            seq == recvNext -> {
                deliverInOrder(payload)
                ackPending = true
                while (true) {
                    val next = ooo.remove(recvNext) ?: break
                    deliverInOrder(next)
                }
            }
            seqGreater(seq, recvNext) -> {
                if (ooo.size < config.rxWindowSegments && !ooo.containsKey(seq)) {
                    ooo[seq] = payload
                    outOfOrderBuffered += 1
                }
                // 重复片与"窗口满"都只更新确认位图：让对端知道我们现在缺哪一片。
                ackPending = true
            }
            else -> {
                // 已交付过的片：重复确认。别丢 ackPending —— 对端可能只是丢了一个确认。
                duplicatesDropped += 1
                ackPending = true
            }
        }
    }

    private fun handleAck(now: Long, ack: Long, ackBits: Long) {
        var newlyAcked = 0
        var iterator = inflight.entries.iterator()
        while (iterator.hasNext()) {
            val entry = iterator.next()
            if (!seqGreater(ack, entry.key)) break
            iterator.remove()
            newlyAcked += 1
        }
        // SACK 位图：bit i = "已收到 ack+1+i"。只标已确认、不立刻释放 ——
        // 释放只能从队首连续进行，否则 sendBase 会跳过一个还缺着的洞。
        for (bit in 0 until 32) {
            if ((ackBits ushr bit) and 1L == 0L) continue
            val entry = inflight[ack + 1 + bit] ?: continue
            if (!entry.acked) {
                entry.acked = true
                newlyAcked += 1
            }
        }
        while (inflight.isNotEmpty() && inflight[inflight.firstKey()]!!.acked) {
            sendBase = inflight.firstKey() + 1
            inflight.remove(inflight.firstKey())
        }
        if (inflight.isEmpty()) sendBase = nextSeq

        if (newlyAcked > 0 || seqGreater(ack, lastPeerAck)) {
            lastPeerAck = ack
            duplicateAcks = 0
            // 有进展就把退避收回来：否则一次抖动之后整条会话都用放大过的 RTO。
            rtoMs = if (config.rtoMs > 0) config.rtoMs.toLong() else DEFAULT_RTO_MS
            repeat(newlyAcked) { growWindow() }
            return
        }
        // 没有任何进展的重复确认：三个就快速重传队首（不必等 RTO 到期）。
        duplicateAcks += 1
        if (duplicateAcks == FAST_RETRANSMIT_DUP_ACKS && inflight.isNotEmpty()) {
            fastRetransmits += 1
            retransmitOldest(now)
        }
    }

    private fun growWindow() {
        cwnd = if (cwnd < ssthresh) cwnd + 1.0 else cwnd + 1.0 / cwnd
        if (cwnd > MAX_CWND) cwnd = MAX_CWND
    }

    private fun sendAckIfPending(now: Long) {
        if (!ackPending) return
        sendDatagram(null, now, 0)
        ackPending = false
    }

    private fun maybeRetransmit(now: Long) {
        if (inflight.isEmpty()) return
        val oldest = inflight[inflight.firstKey()]!!
        if (now - oldest.lastSentMs < rtoMs) return
        rtoFires += 1
        // 超时 = 严重拥塞：窗口降到 1 片、阈值减半（TCP Reno 同口径），并把 RTO 指数退避。
        ssthresh = maxOf(cwnd / 2.0, 2.0)
        cwnd = 1.0
        retransmitOldest(now)
        rtoMs = minOf(rtoMs * 2, config.maxRtoMs.toLong())
    }

    private fun retransmitOldest(now: Long) {
        val key = inflight.keys.firstOrNull() ?: return
        val segment = inflight[key] ?: return
        segment.lastSentMs = now
        sendDatagram(segment.data, now, key)
        segmentsRetransmitted += 1
    }

    private fun sendSegments(now: Long) {
        var sent = 0
        while (sent < config.maxSegmentsPerSend) {
            val available = txBuffer.size - txOffset
            if (available == 0) return
            // 窗口以"未确认片数"计：SACK 标了 acked 的片仍占序号但已确认过，
            // 按未确认数限流才不会把窗口浪费在等对端重组的空洞上。
            val unacked = inflight.values.count { !it.acked }
            if (unacked >= cwnd) return
            val size = minOf(config.payloadPerSegment, available)
            val payload = ByteArray(size) { txBuffer[txOffset + it] }
            val seq = nextSeq
            nextSeq += 1
            txOffset += size
            val segment = SentSegment(payload, now)
            sendDatagram(payload, now, seq)
            inflight[seq] = segment
            sent += 1
        }
    }

    /** 发一条数据报：20 字节头 + 可选载荷。payload 为空 = 纯确认。 */
    private fun sendDatagram(payload: ByteArray?, now: Long, seq: Long) {
        val header = P2pWire.encodeStreamHeader(ticket, seq, recvNext, buildAckBits())
        val datagram = if (payload == null) header else header + payload
        io.send(datagram, peer.host, peer.port)
        segmentsSent += 1
        bytesSent += datagram.size
    }

    /** 位图：bit i = "我已收到 ack+1+i"。 */
    private fun buildAckBits(): Long {
        var bits = 0L
        for (index in 0 until 32) {
            if (ooo.containsKey(recvNext + 1 + index)) bits = bits or (1L shl index)
        }
        return bits
    }

    private fun deliverInOrder(payload: ByteArray) {
        for (byte in payload) rxBytes.add(byte)
        recvNext += 1
        bytesReceived += payload.size
    }

    private fun compactTxBuffer() {
        if (txOffset == 0) return
        if (txOffset >= txBuffer.size) {
            txBuffer.clear()
            txOffset = 0
            return
        }
        // 只在"已经发出一半以上"时才搬，避免每写一次就 O(n) 搬一遍。
        if (txOffset * 2 >= txBuffer.size) {
            val rest = ByteArray(txBuffer.size - txOffset) { txBuffer[txOffset + it] }
            txBuffer.clear()
            for (byte in rest) txBuffer.add(byte)
            txOffset = 0
        }
    }

    private fun seqGreater(a: Long, b: Long): Boolean = (a - b).toInt() > 0

    private companion object {
        const val DEFAULT_RTO_MS = 200L
        const val INITIAL_CWND = 10.0
        const val INITIAL_SSTHRESH = 64.0
        const val MAX_CWND = 256.0
        const val FAST_RETRANSMIT_DUP_ACKS = 3
    }
}

/**
 * 一条可靠流的参数。缺省值与 native `UdpStreamConfig` 同值（MTU 1200 的理由见 `udp_stream.hpp`：
 * 公网常见 1492/1280，丢一个分片就要重传一次，而 1180 字节载荷已经能装下 1 KiB 的 TLS 记录）。
 */
data class UdpStreamConfig(
    /** 初值 RTO。**不要手填定值**：由打洞实测 RTT 经 [deriveInitialRtoMs] 推（裁决 1）。 */
    val rtoMs: Int = 200,
    val maxRtoMs: Int = 3000,
    /** 单次收包等待上限（毫秒）。同时也是"时间每次前进多少"的来源。 */
    val recvPollSliceMs: Int = 20,
    val mtu: Int = 1200,
    /** 乱序缓冲上限（片）；超了就地丢弃更靠后的片，对端按 SACK 重传。 */
    val rxWindowSegments: Int = 96,
    /** 出站字节缓冲上限：写满之后 [UdpStream.write] 返回更少（不是无限增长）。 */
    val txBufferLimitBytes: Int = 1 shl 20,
    val maxDatagramsPerPump: Int = 64,
    val maxSegmentsPerSend: Int = 32,
) {
    /** 每片载荷上限：MTU 减掉 20 字节头。 */
    val payloadPerSegment: Int get() = mtu - P2pWire.STREAM_HEADER_BYTES
}

data class UdpStreamStats(
    val segmentsSent: Long = 0,
    val segmentsRetransmitted: Long = 0,
    val segmentsReceived: Long = 0,
    val duplicatesDropped: Long = 0,
    val outOfOrderBuffered: Long = 0,
    val foreignDatagrams: Long = 0,
    val bytesSent: Long = 0,
    val bytesReceived: Long = 0,
    val rtoFires: Long = 0,
    val fastRetransmits: Long = 0,
    val cwndSegments: Int = 0,
    val rtoCurrentMs: Long = 0,
    val rxWaitingFor: Long = 0,
    val txUnacked: Int = 0,
)
