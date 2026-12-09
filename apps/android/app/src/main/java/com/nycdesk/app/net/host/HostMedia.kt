package com.nycdesk.app.net.host

/**
 * 媒体包编码：20 字节头（小端）+ Annex-B 载荷，与 desktop host 的
 * `native/common/src/media/video_wire.cpp` 逐字段对齐。
 *
 * 分片大小 1200 不是随手取的：它是 `protocol/schema/protocol.toml` 的
 * `max_fragment_payload`，三端同一个数。桌面宿主即使在 TCP 上也按它分片，
 * 主控端的组帧器（`VideoFrameAssembler`）按 `frag_total/frag_index` 收帧——
 * 一个大包一帧也能"通"，但一旦换成 UDP 或中继，口径就分成两份。
 */
internal object HostMedia {

    const val MAX_FRAGMENT_PAYLOAD: Int = 1200

    private const val HEADER_BYTES = 20
    private const val VERSION = 2
    private const val KIND_VIDEO = 0
    private const val FLAG_KEYFRAME = 1
    private const val FLAG_ENDOFFRAME = 2

    /**
     * 把一帧编成若干媒体包。空帧返回空列表（不是一条空包——组帧器会把它当成残帧）。
     *
     * @param frameId 帧序号，同一路流内单调递增；由调用方维护。
     * @param timestampMs 采集时间戳（毫秒，单调时钟）。
     */
    fun packetize(
        frame: EncodedFrame,
        frameId: Long,
        timestampMs: Long,
        displayId: Int = 0,
    ): List<ByteArray> {
        if (frame.data.isEmpty()) return emptyList()
        val total = (frame.data.size + MAX_FRAGMENT_PAYLOAD - 1) / MAX_FRAGMENT_PAYLOAD
        require(total in 1..0xFFFF) { "一帧 ${frame.data.size} 字节超过分片表示上限" }
        val packets = ArrayList<ByteArray>(total)
        for (index in 0 until total) {
            val offset = index * MAX_FRAGMENT_PAYLOAD
            val length = minOf(MAX_FRAGMENT_PAYLOAD, frame.data.size - offset)
            val flags = (if (frame.keyframe) FLAG_KEYFRAME else 0) or
                (if (index + 1 == total) FLAG_ENDOFFRAME else 0)
            val packet = ByteArray(HEADER_BYTES + length)
            writeHeader(
                packet,
                flags = flags,
                frameId = frameId,
                fragIndex = index,
                fragTotal = total,
                timestampMs = timestampMs,
                streamId = frame.streamId,
                displayId = displayId,
            )
            System.arraycopy(frame.data, offset, packet, HEADER_BYTES, length)
            packets += packet
        }
        return packets
    }

    /** 20 字节小端头；偏移与 `[media.header.fields]` 一一对应。 */
    fun writeHeader(
        out: ByteArray,
        flags: Int,
        frameId: Long,
        fragIndex: Int,
        fragTotal: Int,
        timestampMs: Long,
        streamId: Int,
        displayId: Int,
        kind: Int = KIND_VIDEO,
        durationMs: Int = 0,
    ) {
        require(out.size >= HEADER_BYTES) { "媒体头缓冲不足 20 字节" }
        out[0] = VERSION.toByte()
        out[1] = kind.toByte()
        putU16(out, 2, flags)
        putU32(out, 4, frameId)
        putU16(out, 8, fragIndex)
        putU16(out, 10, fragTotal)
        putU32(out, 12, timestampMs)
        out[16] = streamId.toByte()
        out[17] = durationMs.toByte()
        putU16(out, 18, displayId)
    }

    private fun putU16(out: ByteArray, offset: Int, value: Int) {
        out[offset] = (value and 0xFF).toByte()
        out[offset + 1] = ((value ushr 8) and 0xFF).toByte()
    }

    private fun putU32(out: ByteArray, offset: Int, value: Long) {
        out[offset] = (value and 0xFF).toByte()
        out[offset + 1] = ((value ushr 8) and 0xFF).toByte()
        out[offset + 2] = ((value ushr 16) and 0xFF).toByte()
        out[offset + 3] = ((value ushr 24) and 0xFF).toByte()
    }
}
