package com.nycdesk.app.net

/**
 * P2P 线上格式的唯一编码/解码点（NYCD-158）：与 native 的 `udp_stream.hpp` /
 * `udp_punch.hpp` **逐字节一致**，金标向量在 `tests/fixtures/p2p_wire_vectors.json`，
 * 两端各有一条用例对着同一份文件断言。
 *
 * 为什么这一层必须存在且必须只有一份：可靠流的头和打洞探测头都不是"能解出自己发的包"就行 ——
 * 两端各写一个自洽的实现，测出来永远是绿的，真机上却一个字节都对不上（任务书原话：
 * "线上格式必须一致，否则两端不能互通"）。所以这里不发明任何字段，只把已有的字节契约
 * 翻译成 Kotlin，并用同一份向量钉住。
 *
 * 可靠流头（20 字节，**大端**）：
 *   u64 ticket | u32 seq | u32 ack | u32 ack_bits
 * 打洞探测（16 字节）：
 *   'N''Y''C''P' | version(1) | kind(1) | token(2，大端) | ticket(8，大端)
 *
 * 大端这条是**对着 native 实现**定的（`transport/be_wire.hpp` 的 WriteU32/WriteU64 就是
 * 大端），不是照着文档抄的：`udp_stream.hpp` 的头注释原写"小端序"，第一版 Kotlin 照它写，
 * 跨语言金标用例当场红 —— 现在文档也改成了大端。
 */
object P2pWire {
    const val STREAM_HEADER_BYTES = 20
    const val MTU = 1200
    /** 一片能装的最大载荷（MTU 减去 20 字节头）。 */
    const val MAX_PAYLOAD_PER_SEGMENT = MTU - STREAM_HEADER_BYTES

    const val PUNCH_DATAGRAM_BYTES = 16
    val PUNCH_MAGIC = byteArrayOf(0x4E, 0x59, 0x43, 0x50) // 'N''Y''C''P'
    const val PUNCH_VERSION: Byte = 1
    const val PUNCH_KIND_PROBE: Int = 1
    const val PUNCH_KIND_ACK: Int = 2

    /**
     * 生成一张打洞票据：**非负、非零**的 u64。
     *
     * 为什么不能直接 `SecureRandom().nextLong()`：wire 上 `PunchEndpoint.ticket` 是 u64，
     * 而 Kotlin 的 Long 有符号 —— 约一半的随机值落在负数区间，JSON 里就成了
     * `-8123456789012345678`，服务端 `json.Unmarshal` 到 `uint64` 直接报
     * `cannot unmarshal number -… into Go struct field PunchEndpoint.endpoint.ticket of
     * type uint64`，整条 punch_offer 被拒（2026-12-21 实测：约 50% 的 punch_offer 被拒，
     * 症状与「打洞没成」完全一样，只有恰好非负的那次才成功）。
     *
     * 0 是协议里的哨兵（「还没看到主控端的 offer」），所以也不能取 0。
     * 桌面端同一条契约：`native/client/main.cpp` 用 `steady_clock count | 1`，本来就是非负。
     */
    fun newPunchTicket(random: java.util.Random = java.security.SecureRandom()): Long =
        (random.nextLong() ushr 1).coerceAtLeast(1L)

    internal fun putU32BE(out: ByteArray, offset: Int, value: Long) {
        out[offset] = ((value ushr 24) and 0xFF).toByte()
        out[offset + 1] = ((value ushr 16) and 0xFF).toByte()
        out[offset + 2] = ((value ushr 8) and 0xFF).toByte()
        out[offset + 3] = (value and 0xFF).toByte()
    }

    internal fun getU32BE(data: ByteArray, offset: Int): Long =
        ((data[offset].toLong() and 0xFF) shl 24) or
            ((data[offset + 1].toLong() and 0xFF) shl 16) or
            ((data[offset + 2].toLong() and 0xFF) shl 8) or
            (data[offset + 3].toLong() and 0xFF)

    internal fun putU64BE(out: ByteArray, offset: Int, value: Long) {
        putU32BE(out, offset, value ushr 32)
        putU32BE(out, offset + 4, value and 0xFFFFFFFFL)
    }

    internal fun getU64BE(data: ByteArray, offset: Int): Long =
        (getU32BE(data, offset) shl 32) or getU32BE(data, offset + 4)

    /** 一条可靠流的数据报头。ackBits 的 bit0 = ack+1 已收到（TCP SACK 同口径）。 */
    data class StreamHeader(
        val ticket: Long,
        val seq: Long,
        val ack: Long,
        val ackBits: Long,
    )

    fun encodeStreamHeader(ticket: Long, seq: Long, ack: Long, ackBits: Long): ByteArray {
        val out = ByteArray(STREAM_HEADER_BYTES)
        putU64BE(out, 0, ticket)
        putU32BE(out, 8, seq)
        putU32BE(out, 12, ack)
        putU32BE(out, 16, ackBits)
        return out
    }

    fun decodeStreamHeader(data: ByteArray, offset: Int = 0): StreamHeader? {
        if (data.size - offset < STREAM_HEADER_BYTES) return null
        return StreamHeader(
            ticket = getU64BE(data, offset),
            seq = getU32BE(data, offset + 8),
            ack = getU32BE(data, offset + 12),
            ackBits = getU32BE(data, offset + 16),
        )
    }

    fun encodePunchDatagram(kind: Int, token: Int, ticket: Long): ByteArray {
        val out = ByteArray(PUNCH_DATAGRAM_BYTES)
        System.arraycopy(PUNCH_MAGIC, 0, out, 0, 4)
        out[4] = PUNCH_VERSION
        out[5] = kind.toByte()
        out[6] = ((token ushr 8) and 0xFF).toByte()
        out[7] = (token and 0xFF).toByte()
        putU64BE(out, 8, ticket)
        return out
    }

    data class PunchDatagram(val kind: Int, val token: Int, val ticket: Long)

    /**
     * 解一条探测包；不是本协议/版本不对/票不对一律返回 null（与 native 的丢弃判据同一份：
     * 端口上来历不明的数据报不允许进状态机）。
     */
    fun decodePunchDatagram(data: ByteArray, offset: Int = 0, expectedTicket: Long? = null): PunchDatagram? {
        if (data.size - offset < PUNCH_DATAGRAM_BYTES) return null
        for (index in PUNCH_MAGIC.indices) {
            if (data[offset + index] != PUNCH_MAGIC[index]) return null
        }
        if (data[offset + 4] != PUNCH_VERSION) return null
        val token = ((data[offset + 6].toInt() and 0xFF) shl 8) or (data[offset + 7].toInt() and 0xFF)
        val ticket = getU64BE(data, offset + 8)
        if (expectedTicket != null && ticket != expectedTicket) return null
        return PunchDatagram(data[offset + 5].toInt() and 0xFF, token, ticket)
    }
}
