package com.nycdesk.app.media

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class VideoFrameAssemblerTest {
    /** 按 20B 小端头构造媒体包（首字节 version=2）。 */
    private fun pkt(
        frameId: Long,
        fragIndex: Int,
        fragTotal: Int,
        payload: ByteArray,
        timestampMs: Long = 1000L,
        streamId: Int = 0,
        flags: Int = 0,
        displayId: Int = 0,
    ): ByteArray {
        val f = ByteArray(MediaHeader.SIZE + payload.size)
        fun u8(i: Int, v: Int) { f[i] = (v and 0xFF).toByte() }
        fun u16(i: Int, v: Int) { u8(i, v); u8(i + 1, v ushr 8) }
        fun u32(i: Int, v: Long) {
            u8(i, v.toInt()); u8(i + 1, (v ushr 8).toInt())
            u8(i + 2, (v ushr 16).toInt()); u8(i + 3, (v ushr 24).toInt())
        }
        u8(0, MediaHeader.VERSION); u8(1, MediaHeader.KIND_VIDEO)
        u16(2, flags); u32(4, frameId); u16(8, fragIndex); u16(10, fragTotal)
        u32(12, timestampMs); u8(16, streamId); u8(17, 0); u16(18, displayId)
        System.arraycopy(payload, 0, f, MediaHeader.SIZE, payload.size)
        return f
    }

    @Test
    fun header_littleEndianParse() {
        val p = pkt(0x01020304L, 2, 5, byteArrayOf(0xAA.toByte()), timestampMs = 0x05060708L,
            streamId = 1, flags = MediaHeader.FLAG_KEYFRAME, displayId = 3)
        val h = MediaHeader.parse(p)!!
        assertEquals(2, h.version)
        assertEquals(0, h.kind)
        assertEquals(MediaHeader.FLAG_KEYFRAME, h.flags)
        assertEquals(0x01020304L, h.frameId)
        assertEquals(2, h.fragIndex)
        assertEquals(5, h.fragTotal)
        assertEquals(0x05060708L, h.timestampMs)
        assertEquals(1, h.streamId)
        assertEquals(3, h.displayId)
        assertTrue(MediaHeader.isMedia(p))
        assertFalse(MediaHeader.isMedia("{\"kind\":...}".toByteArray()))
    }

    @Test
    fun completesInOrderAndOutOfOrder() {
        val a = VideoFrameAssembler()
        val p0 = pkt(1, 0, 3, byteArrayOf(1, 2), flags = MediaHeader.FLAG_KEYFRAME)
        val p1 = pkt(1, 1, 3, byteArrayOf(3, 4))
        val p2 = pkt(1, 2, 3, byteArrayOf(5), timestampMs = 9999L)
        assertNull(a.onPacket(p0, 0))
        assertNull(a.onPacket(p1, 0))
        val f = a.onPacket(p2, 0)!!
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 5), f.annexB)
        assertEquals(1L, f.frameId)
        assertEquals(9999L, f.timestampMs)  // 取完成那片的 header
        assertTrue(f.keyframe)               // 任一片带 keyframe 位
        assertEquals(0, a.inFlightCount)

        // 乱序：末片先到
        val b = VideoFrameAssembler()
        assertNull(b.onPacket(pkt(2, 2, 3, byteArrayOf(5)), 0))
        assertNull(b.onPacket(pkt(2, 0, 3, byteArrayOf(1, 2)), 0))
        val g = b.onPacket(pkt(2, 1, 3, byteArrayOf(3, 4)), 0)!!
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 5), g.annexB)
    }

    @Test
    fun duplicateFragmentIsIdempotent() {
        val a = VideoFrameAssembler()
        a.onPacket(pkt(3, 0, 2, byteArrayOf(1)), 0)
        a.onPacket(pkt(3, 0, 2, byteArrayOf(9)), 0)  // 重复 index=0，不应再增加计数
        assertNull(a.onPacket(pkt(3, 0, 2, byteArrayOf(9)), 0))
        val f = a.onPacket(pkt(3, 1, 2, byteArrayOf(2)), 0)!!
        assertArrayEquals(byteArrayOf(1, 2), f.annexB)  // 保留首次到达的片
    }

    @Test
    fun fragTotalMismatchResets() {
        val a = VideoFrameAssembler()
        a.onPacket(pkt(4, 0, 3, byteArrayOf(1)), 0)
        a.onPacket(pkt(4, 1, 3, byteArrayOf(2)), 0)
        // 同 frame_id 突然 fragTotal=2：丢弃旧状态重建
        assertNull(a.onPacket(pkt(4, 0, 2, byteArrayOf(7)), 0))
        assertEquals(1, a.droppedMismatchCount)
        val f = a.onPacket(pkt(4, 1, 2, byteArrayOf(8)), 0)!!
        assertArrayEquals(byteArrayOf(7, 8), f.annexB)
    }

    @Test
    fun streamFilterAndTimeout() {
        val a = VideoFrameAssembler()
        // stream_id=2（client→host）应被丢弃
        assertNull(a.onPacket(pkt(5, 0, 1, byteArrayOf(1), streamId = 2), 0))
        assertEquals(1, a.droppedStreamCount)

        // stream 0/1 正常
        assertNotNull(a.onPacket(pkt(6, 0, 1, byteArrayOf(1), streamId = 1), 0))

        // 超时：单片帧在 121ms 后 prune 应丢弃
        val b = VideoFrameAssembler(timeoutMs = 120)
        b.onPacket(pkt(7, 0, 2, byteArrayOf(1)), 0)
        assertEquals(1, b.prune(121))
        assertEquals(1, b.droppedTimeoutCount)
        assertEquals(0, b.inFlightCount)
    }

    @Test
    fun nonMediaRejected() {
        val a = VideoFrameAssembler()
        assertNull(a.onPacket("not a media frame".toByteArray(), 0))
        assertNull(a.onPacket(byteArrayOf(2, 0), 0)) // 太短
    }
}
