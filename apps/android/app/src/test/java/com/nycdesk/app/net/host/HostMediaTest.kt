package com.nycdesk.app.net.host

import com.nycdesk.app.media.MediaHeader
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** 媒体包：20 字节头 + 1200 字节分片，必须能被**主控端既有的解析器**原样认出。 */
class HostMediaTest {

    @Test
    fun `一帧按 1200 字节分片且能按原顺序拼回`() {
        val frame = sampleFrame(size = 3_000)
        val packets = HostMedia.packetize(frame, frameId = 7, timestampMs = 1234, displayId = 0)

        assertEquals(3, packets.size)
        val reassembled = ArrayList<Byte>(frame.data.size)
        packets.forEachIndexed { index, packet ->
            val header = MediaHeader.parse(packet)!!
            assertEquals(MediaHeader.KIND_VIDEO, header.kind)
            assertEquals(7L, header.frameId)
            assertEquals(index, header.fragIndex)
            assertEquals(3, header.fragTotal)
            assertEquals(1234L, header.timestampMs)
            assertEquals(0, header.streamId)
            assertEquals(0, header.displayId)
            assertEquals(index == 2, header.flags and MediaHeader.FLAG_ENDOFFRAME != 0)
            assertEquals(true, header.flags and MediaHeader.FLAG_KEYFRAME != 0)
            reassembled.addAll(packet.copyOfRange(MediaHeader.SIZE, packet.size).toList())
        }
        assertArrayEquals(frame.data, reassembled.toByteArray())
    }

    @Test
    fun `非关键帧不带关键帧标志`() {
        val packets = HostMedia.packetize(sampleFrame(size = 64, keyframe = false), 1, 0)
        assertEquals(1, packets.size)
        val header = MediaHeader.parse(packets.single())!!
        assertFalse("非关键帧不许带 keyframe 位", header.flags and MediaHeader.FLAG_KEYFRAME != 0)
        assertTrue(header.flags and MediaHeader.FLAG_ENDOFFRAME != 0)
    }

    @Test
    fun `摄像头流号原样带到每一片`() {
        val frame = sampleFrame(size = 100).copy(streamId = 1)
        val packets = HostMedia.packetize(frame, frameId = 9, timestampMs = 5)
        assertTrue(packets.all { MediaHeader.parse(it)!!.streamId == 1 })
    }

    @Test
    fun `空帧不产生任何包`() {
        val frame = sampleFrame(size = 8).copy(data = ByteArray(0))
        assertTrue(HostMedia.packetize(frame, 1, 0).isEmpty())
    }

    @Test
    fun `头字段偏移与小端口径可被既有解析器逐字段读出`() {
        val out = ByteArray(20)
        HostMedia.writeHeader(
            out,
            flags = 3,
            frameId = 0x01020304,
            fragIndex = 2,
            fragTotal = 5,
            timestampMs = 0x0A0B0C0D,
            streamId = 1,
            displayId = 0x1234,
            kind = 0,
            durationMs = 21,
        )
        val header = MediaHeader.parse(out)!!
        assertEquals(2, header.version)
        assertEquals(0x01020304L, header.frameId)
        assertEquals(2, header.fragIndex)
        assertEquals(5, header.fragTotal)
        assertEquals(0x0A0B0C0DL, header.timestampMs)
        assertEquals(1, header.streamId)
        assertEquals(21, header.durationMs)
        assertEquals(0x1234, header.displayId)
        assertEquals(3, header.flags)
    }
}
