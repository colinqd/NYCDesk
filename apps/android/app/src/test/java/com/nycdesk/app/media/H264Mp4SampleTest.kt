package com.nycdesk.app.media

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
        assertTrue(sample.bytes.isEmpty())
    }
}
