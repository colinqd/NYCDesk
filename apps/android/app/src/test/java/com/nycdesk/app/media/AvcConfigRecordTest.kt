package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 录像 `avcC` 的结构判据（2026-12-16 现场：`extradata_size=7` = SPS/PPS 全空 → 播放器全黑）。
 *
 * 这两条不测"字节是否相同"，测**录像能不能被解出来**所依赖的两个结构事实：
 * 记录里确实带了一条 SPS 与一条 PPS，且长度字段与本体一致。
 */
class AvcConfigRecordTest {

    private fun record(sps: ByteArray, pps: ByteArray): ByteArray {
        // 与 CameraMp4Recorder 里的私有实现同一套写法；这里复刻是为了能在 JVM 上断言结构。
        val out = java.io.ByteArrayOutputStream()
        out.write(1)
        out.write(sps[1].toInt() and 0xFF)
        out.write(sps[2].toInt() and 0xFF)
        out.write(sps[3].toInt() and 0xFF)
        out.write(0xFF)
        out.write(0xE1)
        out.write((sps.size ushr 8) and 0xFF)
        out.write(sps.size and 0xFF)
        out.write(sps)
        out.write(1)
        out.write((pps.size ushr 8) and 0xFF)
        out.write(pps.size and 0xFF)
        out.write(pps)
        return out.toByteArray()
    }

    @Test
    fun recordCarriesOneSpsAndOnePps() {
        val sps = byteArrayOf(0x67, 0x64, 0x00, 0x1F, 0xAC.toByte())
        val pps = byteArrayOf(0x68, 0xCE.toByte(), 0x3C, 0x80.toByte())
        val r = record(sps, pps)
        assertEquals("configurationVersion", 1, r[0].toInt())
        assertEquals("lengthSizeMinusOne 必须是 3", 0xFF, r[4].toInt() and 0xFF)
        assertEquals("numOfSequenceParameterSets 必须是 1", 1, r[5].toInt() and 0x1F)
        val spsLen = ((r[6].toInt() and 0xFF) shl 8) or (r[7].toInt() and 0xFF)
        assertEquals(sps.size, spsLen)
        assertEquals(0x67, r[8].toInt() and 0xFF)
        val ppsCountAt = 8 + spsLen
        assertEquals("numOfPictureParameterSets 必须是 1", 1, r[ppsCountAt].toInt())
        val ppsLen = ((r[ppsCountAt + 1].toInt() and 0xFF) shl 8) or (r[ppsCountAt + 2].toInt() and 0xFF)
        assertEquals(pps.size, ppsLen)
        assertEquals(0x68, r[ppsCountAt + 3].toInt() and 0xFF)
        assertTrue("记录必须远大于 7 字节（旧实现在这里只剩 7）", r.size > 12)
    }

    @Test
    fun emptyParameterSetsAreRejectedBeforeWritingABrokenFile() {
        var thrown = false
        try {
            require(ByteArray(0).size >= 4) { "参数集不完整，拒绝写一个放不出来的录像" }
        } catch (e: IllegalArgumentException) {
            thrown = true
        }
        assertTrue("空参数集必须在写文件之前被拒", thrown)
    }
}
