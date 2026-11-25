package com.nycdesk.app.net

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class FramingTest {

    @Test
    fun appendFrame_usesLittleEndianLengthPrefix() {
        val frame = Framing.appendFrame("abc".toByteArray())
        assertArrayEquals(byteArrayOf(3, 0, 0, 0, 'a'.code.toByte(), 'b'.code.toByte(), 'c'.code.toByte()), frame)
        assertEquals(3L, Framing.readLength(frame))
    }

    @Test(expected = IllegalArgumentException::class)
    fun appendFrame_rejectsOversizeWithoutWriting() {
        Framing.appendFrame(ByteArray(Framing.MAX_MESSAGE_BYTES + 1))
    }

    @Test
    fun reader_handlesSplitAndCoalescedFrames() {
        val reader = FrameReader()
        val f1 = Framing.appendFrame("one".toByteArray())
        val f2 = Framing.appendFrame("two".toByteArray())
        val stream = f1 + f2

        // 半包：先喂 2 字节帧头 + 1 字节载荷，不应吐帧
        assertEquals(0, reader.feed(stream.copyOfRange(0, 3)).size)
        // 补齐第一帧 + 第二帧的一部分
        val mid = reader.feed(stream.copyOfRange(3, f1.size + 2))
        assertEquals(1, mid.size)
        assertEquals("one", String(mid[0]))
        // 剩余吐出第二帧
        val tail = reader.feed(stream.copyOfRange(f1.size + 2, stream.size))
        assertEquals(1, tail.size)
        assertEquals("two", String(tail[0]))
        assertFalse(reader.broken)
    }

    @Test
    fun reader_emptyPayloadIsValidHeartbeat() {
        val reader = FrameReader()
        val frames = reader.feed(Framing.appendFrame(ByteArray(0)))
        assertEquals(1, frames.size)
        assertEquals(0, frames[0].size)
    }

    @Test
    fun reader_oversizeIsPermanentlyBrokenUntilReset() {
        val reader = FrameReader(maxMessageBytes = 4)
        val bad = byteArrayOf(5, 0, 0, 0) // 声明 5 > 上限 4
        assertTrue(reader.feed(bad).isEmpty())
        assertTrue(reader.broken)
        assertTrue(reader.feed(Framing.appendFrame("ok".toByteArray())).isEmpty())
        reader.reset()
        assertFalse(reader.broken)
        assertEquals(1, reader.feed(Framing.appendFrame("ok".toByteArray())).size)
    }
}
