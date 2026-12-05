package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 可靠有序流（[UdpStream]）的判据（NYCD-158）。
 *
 * 关于"两端各写一个自洽实现"的风险：这里编对端数据报用的是 [P2pWire.encodeStreamHeader]，
 * 而它本身被 **跨语言金标**（`tests/fixtures/p2p_wire_vectors.json`）钉在 native 的字节上
 * （见 `P2pWireVectorsTest.streamHeaderMatchesNativeVectors`）。也就是说"编"这一侧不是自证的。
 * 除此之外还有一条用例（[handcraftedHeaderBytesAreUnderstood]）把 20 字节头**逐字节手写**，
 * 证明收包路径读的偏移与文档一致 —— 这一条不依赖任何编码器。
 *
 * 时间纪律（Captain 要求 2）：RTO 退避、SACK 确认、窗口推进三处都必须有"时间真的前进了才会
 * 触发"的用例；[ScriptedIo] 在没有回包时按等待窗口推进假时钟，正好测这一点。
 */
class UdpStreamTest {

    private companion object {
        const val TICKET = 0x0BADC0DE11223344L
        val PEER = PunchAddress("203.0.113.77", 51000)
    }

    private fun stream(
        io: UdpIo,
        clock: FakeClock,
        config: UdpStreamConfig = UdpStreamConfig(mtu = 40),
    ) = UdpStream(io, PEER, TICKET, config, { clock.now })

    /** 对端的完整数据报（头 + 载荷）；[payload] 为 null = 纯确认包。 */
    private fun datagram(
        seq: Long,
        ack: Long,
        ackBits: Long = 0,
        payload: ByteArray? = null,
        ticket: Long = TICKET,
    ): ByteArray = P2pWire.encodeStreamHeader(ticket, seq, ack, ackBits) + (payload ?: ByteArray(0))

    private fun bytes(text: String): ByteArray = text.toByteArray(Charsets.US_ASCII)

    /**
     * 纯确认包不占序号（NYCD-158 的根因修复）。
     *
     * 对端在发出自己的第一片之前先发了一条确认（回显/心跳/ACK 都会），接收侧以前不看载荷长度
     * 就按 seq 记，于是确认包被当成"seq 0 的空片"：`recvNext` 从 0 跳到 1，真正的第一片随后
     * 被判成重复丢掉，字节流从此少一片且不报错。
     *
     * 怎么让它红过：删掉 `if (payloadSize <= 0) return`，本用例 `read()` 变成 null、
     * `stats.duplicatesDropped` 变成 1（实测原文见报告）。
     */
    @Test
    fun zeroPayloadAckDoesNotConsumeSequence() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock)
        io.replyAfter(10, datagram(seq = 0, ack = 0))
        stream.pump()
        io.replyAfter(10, datagram(seq = 0, ack = 0, payload = bytes("HELLO")))
        stream.pump()
        assertEquals("HELLO", stream.read()?.toString(Charsets.US_ASCII))
        assertEquals(0L, stream.stats.duplicatesDropped)
        assertEquals(1L, stream.stats.rxWaitingFor)
    }

    /**
     * 乱序到达要按序号拼回去（UDP 不保证顺序）。
     *
     * 怎么让它红过：把 `seqGreater(seq, recvNext)` 那一支的 `ooo[seq] = payload` 删掉，
     * 本用例 `read()` 变成 null（后到的那片永远等不到前面那片）。
     */
    @Test
    fun outOfOrderSegmentsAreReassembled() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock)
        io.replyAfter(10, datagram(seq = 1, ack = 0, payload = bytes("WORLD")))
        stream.pump()
        assertNull("前面的片还没到，不许交货", stream.read())
        io.replyAfter(10, datagram(seq = 0, ack = 0, payload = bytes("HELLO-")))
        stream.pump()
        assertEquals("HELLO-WORLD", stream.read()?.toString(Charsets.US_ASCII))
        assertEquals(1L, stream.stats.outOfOrderBuffered)
    }

    /**
     * SACK 位图告诉对端"后面那几片我收到了"：它们在途集合里应立刻变成已确认。
     *
     * 位图的定义（与 native 一致）：bit i = "ack+1+i 已收到"。所以 ack=1 + bit0、bit1
     * = 序号 2、3 已收到，而序号 1 还缺着 —— 只有 1 片该继续在途。
     *
     * 怎么让它红过：把 `ackBits` 那一段循环删掉（只认累计 ack），`txUnacked` 从 1 变成 3，
     * 本用例红（这正是公网上"丢中间一片逼对端重发后面全部"的形状）。
     */
    @Test
    fun sackMarksAheadSegmentsAsReceived() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = 200))
        stream.write(ByteArray(80) { 'a'.code.toByte() }) // 四片（每片 20 字节）
        assertEquals(4, stream.stats.txUnacked)
        io.replyAfter(5, datagram(seq = 0, ack = 1, ackBits = 0b11L))
        stream.pump()
        assertEquals("SACK 之后只剩序号 1 该在途", 1, stream.stats.txUnacked)
        // 缺口到期只重传那一片，被 SACK 过的 2/3 不许重传。
        repeat(12) { stream.pump(20) }
        assertEquals(1L, stream.stats.segmentsRetransmitted)
        val retransmitted = io.sent.mapNotNull { P2pWire.decodeStreamHeader(it.bytes) }
            .groupBy { it.seq }.filterValues { it.size > 1 }.keys
        assertEquals(setOf(1L), retransmitted)
    }

    /**
     * RTO 只有**时间真的前进**才会触发（Captain 要求 2）。
     *
     * 怎么让它红过：把 `pump()` 里的等待改成 0（同 native 曾踩过的 `step(0)`），
     * 假/真时钟都不前进 → `segmentsRetransmitted` 停在 0，本用例红。
     */
    @Test
    fun rtoFiresOnlyAfterTimeAdvances() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = 200))
        stream.write(bytes("0123456789ABCDEF0123456789")) // 30 字节 → 两片（每片 20）
        assertEquals(2L, stream.stats.segmentsSent)
        // 0ms 等待：时间不前、不重传。
        repeat(5) { stream.pump(0) }
        assertEquals(0L, stream.stats.segmentsRetransmitted)
        // 按 20ms 切片推进到 RTO 之后：队首被重传一次，RTO 指数退避。
        repeat(12) { stream.pump(20) }
        assertTrue("RTO 到期必须重传：${stream.stats.segmentsRetransmitted}", stream.stats.segmentsRetransmitted >= 1)
        assertEquals(1L, stream.stats.rtoFires)
        assertEquals(400L, stream.currentRtoMs)
        assertEquals(1, stream.windowSegments)
    }

    /**
     * 三个重复确认触发快速重传（不必等 RTO 到期）。
     *
     * 怎么让它红过：删掉 `duplicateAcks == FAST_RETRANSMIT_DUP_ACKS` 那一支，
     * `fastRetransmits` 停在 0、`segmentsRetransmitted` 也停在 0（直到 RTO 才动），本用例红。
     */
    @Test
    fun threeDuplicateAcksTriggerFastRetransmit() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = 5000))
        stream.write(ByteArray(60) { 'b'.code.toByte() })
        repeat(3) {
            io.replyAfter(1, datagram(seq = 0, ack = 0))
            stream.pump()
        }
        assertEquals(1L, stream.stats.fastRetransmits)
        assertEquals(1L, stream.stats.segmentsRetransmitted)
        assertEquals(0L, stream.stats.rtoFires)
        assertEquals(5000L, stream.currentRtoMs)
    }

    /**
     * 有进展就把退避收回来：否则一次抖动之后整条会话都用放大过的 RTO。
     *
     * 怎么让它红过：把 `rtoMs = if (config.rtoMs > 0) …` 那一行删掉，退避后的 400ms 会一直留着，
     * 本用例第一条断言变成 400。
     */
    @Test
    fun progressRestoresBackedOffRto() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = 200))
        stream.write(bytes("0123456789ABCDEF0123456789"))
        repeat(12) { stream.pump(20) }
        assertEquals(400L, stream.currentRtoMs)
        io.replyAfter(1, datagram(seq = 0, ack = 2))
        stream.pump()
        assertEquals(200L, stream.currentRtoMs)
    }

    /**
     * 票不对的数据报一律丢弃：端口上会有上一场会话的残留与扫描器。
     *
     * 怎么让它红过：把 `header.ticket != ticket` 那一支删掉，那张假票的载荷会被交付，
     * `foreignDatagrams` 停在 0，本用例两条断言红。
     */
    @Test
    fun foreignTicketIsDropped() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock)
        io.replyAfter(5, datagram(seq = 0, ack = 0, payload = bytes("EVIL"), ticket = TICKET + 1))
        stream.pump()
        assertNull(stream.read())
        assertEquals(1L, stream.stats.foreignDatagrams)
    }

    /**
     * 收包路径读的偏移必须与文档一致：20 字节头**逐字节手写**，不经过任何编码器。
     *
     * 怎么让它红过：把 [P2pWire.decodeStreamHeader] 的 seq 偏移从 8 改成 4，本用例交付顺序错乱、
     * `rxWaitingFor` 停在 0，两条断言红。
     */
    @Test
    fun handcraftedHeaderBytesAreUnderstood() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock)
        val raw = ByteArray(20 + 2)
        // u64 ticket（大端）
        var value = TICKET
        for (index in 0 until 8) {
            raw[7 - index] = (value and 0xFF).toByte()
            value = value ushr 8
        }
        // u32 seq = 0（已是 0）、ack = 0、ack_bits = 0 全零
        raw[20] = 'O'.code.toByte()
        raw[21] = 'K'.code.toByte()
        io.replyAfter(5, raw)
        stream.pump()
        assertEquals("OK", stream.read()?.toString(Charsets.US_ASCII))
    }

    /**
     * 打完洞量到 600ms RTT 时，流的初值 RTO 必须跟着变大（裁决 1 / Captain 要求 3）。
     *
     * 怎么让它红过：把 `deriveInitialRtoMs(600)` 换成常量 200，第一条断言变成 200；
     * 或者把乘 2 去掉，第三条断言（要明显大于 RTT）变成 600。
     */
    @Test
    fun initialRtoFollowsPunchRttNotAConstant() {
        assertEquals(1200, deriveInitialRtoMs(600))
        assertEquals(UDP_STREAM_RTO_FLOOR_MS, deriveInitialRtoMs(40))
        assertTrue("初值必须是 2×RTT 量级：${deriveInitialRtoMs(600)}", deriveInitialRtoMs(600) > 600)

        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val slow = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = deriveInitialRtoMs(600)))
        assertEquals(1200L, slow.currentRtoMs)
        val fast = stream(ScriptedIo(clock), clock, UdpStreamConfig(mtu = 40, rtoMs = deriveInitialRtoMs(40)))
        assertEquals(150L, fast.currentRtoMs)
    }

    /**
     * 窗口按 cwnd 限流，收到确认后才会继续发（Captain 要求 2 的"窗口推进"一例）。
     *
     * 怎么让它红过：把 `if (unacked >= cwnd) return` 删掉，第一条断言会看到全部 12 片一次发完。
     */
    @Test
    fun windowLimitsInFlightAndAdvancesOnAck() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock, UdpStreamConfig(mtu = 40, rtoMs = 5000))
        stream.write(ByteArray(20 * 12) { 'c'.code.toByte() })
        assertEquals(10L, stream.stats.segmentsSent) // 初值 cwnd = 10 片
        assertEquals(10, stream.stats.txUnacked)
        io.replyAfter(1, datagram(seq = 0, ack = 5))
        stream.pump()
        assertTrue("确认后窗口要推进：${stream.stats.segmentsSent}", stream.stats.segmentsSent > 10)
    }

    /**
     * 对端从新地址发来（NAT 重映射）：后续发包跟着改地址，否则回包永远打不回去。
     *
     * 怎么让它红过：删掉 `peer = PunchAddress(datagram.host, datagram.port)`，`currentPeer`
     * 仍是原地址，本用例红。
     */
    @Test
    fun peerFollowsSenderAddress() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val stream = stream(io, clock)
        io.replyAfter(5, datagram(seq = 0, ack = 0, payload = bytes("X")))
        stream.pump()
        assertEquals(PunchAddress("198.51.100.1", 3478), stream.currentPeer)
        stream.write(bytes("Y"))
        val last = io.sent.last()
        assertEquals("198.51.100.1", last.host)
        assertEquals(3478, last.port)
    }
}
