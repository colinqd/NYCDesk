package com.nycdesk.app.media

import com.nycdesk.app.protocol.AnnexB
import com.nycdesk.app.protocol.H264Mp4Sample

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class H264Mp4SampleTest {
    private fun nal(type: Int, payload: ByteArray = byteArrayOf(0x55)): ByteArray =
        AnnexB.START_CODE + byteArrayOf(type.toByte()) + payload

    @Test
    fun convertsAnnexBToFourByteLengthPrefixedAvcAndRemovesOutOfBandSets() {
        val frame = nal(7, byteArrayOf(1, 2)) + nal(8, byteArrayOf(3)) +
            nal(5, byteArrayOf(4, 5, 6)) + nal(6, byteArrayOf(7))
        val sample = H264Mp4Sample.fromAnnexB(frame)
        assertTrue(sample.hasVideo)
        assertTrue(sample.hasIdr)
        assertArrayEquals(
            byteArrayOf(
                0, 0, 0, 4, 5, 4, 5, 6,
                0, 0, 0, 2, 6, 7,
            ),
            sample.bytes,
        )
    }

    @Test
    fun reportsNoVideoForParameterSetOnlyAccessUnit() {
        val sample = H264Mp4Sample.fromAnnexB(nal(7) + nal(8))
        assertFalse(sample.hasVideo)
        assertFalse(sample.hasIdr)
        assertTrue(sample.bytes.isEmpty())
    }

    @Test
    fun codecSpecificDataUsesExactlyOneAnnexBStartCode() {
        val bareSps = byteArrayOf(0x67, 1, 2)
        val prefixedPps = nal(8, byteArrayOf(3, 4))
        assertArrayEquals(AnnexB.START_CODE + bareSps, H264Mp4Sample.codecSpecificData(bareSps))
        assertArrayEquals(AnnexB.START_CODE + byteArrayOf(0x68, 3, 4), H264Mp4Sample.codecSpecificData(prefixedPps))
    }
}
