package com.nycdesk.app.media

/**
 * 媒体包头（20 字节小端），字段口径来自 protocol/schema/protocol.toml:441-457，
 * 与 native protocol_gen.hpp::MediaHeader / UnpackMediaHeader 逐字段对齐。
 *
 * 判别：媒体包首字节 = kProtocolVersion = 2（video_wire.cpp:41），
 * 控制 JSON 首字节 = '{'(0x7B)，两者互斥。[u32 LE][payload] 的外层 framing 由 Framing.kt 处理。
 *
 * 载荷 = frame.copyOfRange(20, frame.size)，明文 Annex-B H.264（不解密，Encrypted bit3 未启用）。
 * schema_rev 24（NYCD-154）：offset 17 由 `reserved` 改名 `duration_ms`（音频每帧的时长；
 * 视频帧恒 0 = 未知）。字节数与偏移都没变，所以老被控端（写 0）与本端仍然互操作。
 */
data class MediaHeader(
    val version: Int,
    val kind: Int,
    val flags: Int,
    val frameId: Long,
    val fragIndex: Int,
    val fragTotal: Int,
    val timestampMs: Long,
    val streamId: Int,
    /** 本帧时长（毫秒）。音频必填（21/22），视频恒 0（未知）。 */
    val durationMs: Int,
    val displayId: Int,
) {
    companion object {
        const val SIZE = 20
        const val VERSION: Int = 2            // kProtocolVersion（video_wire.cpp:63 实际写 2，虽 schema doc 写 1）
        const val KIND_VIDEO: Int = 0
        // schema_rev 24：kind=1 是音频（MediaKind::Audio 的 wire 值，早已在 schema 里定义，
        // 本轮才有生产者）。音频走**自己的流号** 3：0 是桌面、1 是摄像头、2 是 client→host。
        const val KIND_AUDIO: Int = 1
        const val STREAM_AUDIO: Int = 3
        const val FLAG_KEYFRAME: Int = 1 shl 0
        const val FLAG_ENDOFFRAME: Int = 1 shl 1

        /** 首字节判别媒体包（0x02 = kProtocolVersion）。 */
        fun isMedia(frame: ByteArray): Boolean =
            frame.size >= SIZE && (frame[0].toInt() and 0xFF) == VERSION

        /** 解析 20B 小端头；非媒体包或长度不足返回 null。 */
        fun parse(frame: ByteArray): MediaHeader? {
            if (!isMedia(frame)) return null
            return MediaHeader(
                version = u8(frame, 0),
                kind = u8(frame, 1),
                flags = u16(frame, 2),
                frameId = u32(frame, 4),
                fragIndex = u16(frame, 8),
                fragTotal = u16(frame, 10),
                timestampMs = u32(frame, 12),
                streamId = u8(frame, 16),
                durationMs = u8(frame, 17),
                displayId = u16(frame, 18),
            )
        }

        private fun u8(b: ByteArray, i: Int): Int = b[i].toInt() and 0xFF
        private fun u16(b: ByteArray, i: Int): Int = u8(b, i) or (u8(b, i + 1) shl 8)
        private fun u32(b: ByteArray, i: Int): Long =
            (u8(b, i).toLong()) or
                (u8(b, i + 1).toLong() shl 8) or
                (u8(b, i + 2).toLong() shl 16) or
                (u8(b, i + 3).toLong() shl 24)
    }
}
