package com.nycdesk.app.media

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * [AnnexB] / [ParameterSetCache] 的单测。
 *
 * 这就是「每个关键帧能独立解码」那条需求的判据：对端只有在关键帧自带 SPS/PPS 时
 * 才能从这一帧开始解出画面。没有它，换分辨率重建编码器之后对端要等下一次重建
 * ——用户看到的是黑屏，而链路上一个错误都没有。
 */
class AnnexBTest {

    @Test
    fun scansStartCodesAndNalTypes() {
        val frame = annexB(testSps, testPps, testIdr)
        val scan = AnnexB.scan(frame)
        assertEquals(3, scan.startCodes)
        assertTrue(scan.sps)
        assertTrue(scan.pps)
        assertTrue(scan.idr)
        assertTrue(scan.hasParameterSets)
    }

    @Test
    fun countsFourByteStartCodeOnce() {
        // 4 字节起始码里也含 00 00 01：不规避的话一帧的起始码个数会凭空翻倍。
        val frame = annexB(testIdr, testSlice)
        assertEquals(2, AnnexB.scan(frame).startCodes)
    }

    @Test
    fun deltaFrameHasNoParameterSets() {
        val scan = AnnexB.scan(annexB(testSlice))
        assertFalse(scan.idr)
        assertFalse(scan.hasParameterSets)
    }

    @Test
    fun forEachNalWalksEveryNalInOrder() {
        val frame = annexB(testIdr, testSps, testPps)
        val types = mutableListOf<Int>()
        AnnexB.forEachNal(frame) { type, _, _ -> types += type }
        assertEquals(listOf(AnnexB.NAL_IDR, AnnexB.NAL_SPS, AnnexB.NAL_PPS), types)
    }

    @Test
    fun forEachNalAgreesWithScanOnFramesWithoutParameterSets() {
        var visited = 0
        AnnexB.forEachNal(annexB(testSlice)) { _, _, _ -> visited++ }
        assertEquals(AnnexB.scan(annexB(testSlice)).startCodes, visited)
    }

    @Test
    fun prefixFromCsdAddsStartCodesToBareNals() {
        val prefix = AnnexB.prefixFromCsd(testSps, testPps)
        assertArrayEquals(AnnexB.START_CODE + testSps + AnnexB.START_CODE + testPps, prefix)
    }

    @Test
    fun prefixFromCsdDoesNotDoubleTheStartCode() {
        // 有的实现把起始码也塞进 csd：再补一个就会拼出「两个起始码夹一个空 NAL」。
        val csd = AnnexB.START_CODE + testSps
        val prefix = AnnexB.prefixFromCsd(csd, null)
        assertArrayEquals(AnnexB.START_CODE + testSps, prefix)
        // 3 字节起始码也统一成 4 字节（混排时肉眼判断题会变难）。
        assertArrayEquals(AnnexB.START_CODE + testPps, AnnexB.prefixFromCsd(byteArrayOf(0, 0, 1) + testPps, null))
    }

    @Test
    fun prefixFromCsdWithOnlyOneHalfIsUsableButIncomplete() {
        val prefix = AnnexB.prefixFromCsd(null, testPps)
        assertArrayEquals(AnnexB.START_CODE + testPps, prefix)
    }

    @Test
    fun keyframeWithoutParameterSetsGetsPrefix() {
        val prefix = AnnexB.prefixFromCsd(testSps, testPps)
        val frame = annexB(testIdr)
        val out = AnnexB.ensureParameterSets(frame, prefix, keyframe = true)
        assertArrayEquals(prefix + frame, out)
        assertEquals(AnnexB.scan(out).startCodes, 3)
    }

    @Test
    fun keyframeCarryingItsOwnParameterSetsIsLeftAlone() {
        val prefix = AnnexB.prefixFromCsd(testSps, testPps)
        val frame = annexB(testSps, testPps, testIdr)
        assertSame(frame, AnnexB.ensureParameterSets(frame, prefix, keyframe = true))
    }

    @Test
    fun deltaFramesNeverGetPrefix() {
        val prefix = AnnexB.prefixFromCsd(testSps, testPps)
        val frame = annexB(testSlice)
        assertSame(frame, AnnexB.ensureParameterSets(frame, prefix, keyframe = false))
    }

    @Test
    fun emptyPrefixChangesNothing() {
        val frame = annexB(testIdr)
        assertSame(frame, AnnexB.ensureParameterSets(frame, ByteArray(0), keyframe = true))
    }

    @Test
    fun prefixingIsIdempotent() {
        val prefix = AnnexB.prefixFromCsd(testSps, testPps)
        val once = AnnexB.ensureParameterSets(annexB(testIdr), prefix, keyframe = true)
        val twice = AnnexB.ensureParameterSets(once, prefix, keyframe = true)
        assertSame(once, twice)
    }

    @Test
    fun cacheLearnsFromCsd() {
        val cache = ParameterSetCache()
        assertFalse(cache.hasParameterSets)
        assertEquals(0, cache.prefix().size)

        assertTrue(cache.observeCsd(testSps, testPps))
        assertTrue(cache.hasParameterSets)
        assertArrayEquals(AnnexB.START_CODE + testSps + AnnexB.START_CODE + testPps, cache.prefix())
    }

    @Test
    fun cacheWantsBothHalves() {
        val cache = ParameterSetCache()
        assertTrue(cache.observeCsd(testSps, null))
        assertFalse(cache.hasParameterSets)
        assertEquals(0, cache.prefix().size)
    }

    @Test
    fun cacheLearnsFromStreamAndNormalizesStartCodes() {
        val cache = ParameterSetCache()
        assertTrue(cache.observeAnnexB(annexB3(testSps, testPps, testIdr)))
        assertArrayEquals(AnnexB.START_CODE + testSps + AnnexB.START_CODE + testPps, cache.prefix())
    }

    @Test
    fun cacheReplacesParameterSetsWhenResolutionChanges() {
        val cache = ParameterSetCache()
        cache.observeCsd(testSps, testPps)
        val newSps = nal(AnnexB.NAL_SPS, byteArrayOf(0x42, 0x00, 0x28, 0x11))
        assertTrue(cache.observeAnnexB(annexB(newSps, testIdr)))
        assertArrayEquals(AnnexB.START_CODE + newSps + AnnexB.START_CODE + testPps, cache.prefix())
    }

    @Test
    fun cacheReportsNoChangeForTheSameParameterSets() {
        val cache = ParameterSetCache()
        assertTrue(cache.observeCsd(testSps, testPps))
        assertFalse(cache.observeCsd(testSps, testPps))
        assertFalse(cache.observeAnnexB(annexB(testSps, testPps, testIdr)))
    }
}
