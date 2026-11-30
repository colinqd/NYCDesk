package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「要不要向对端要 IDR」的判定与限频。
 *
 * 覆盖意义：这套判定直接决定「丢关键帧之后卡 3 秒」还是「1 秒内换回新 IDR」；
 * 限频写错的方向是把上行打满（弱网时更糟），所以两条触发路径的节流都要钉住。
 */
class KeyframeResyncTest {

    @Test
    fun `关键帧被丢后立刻要一次，一秒内不重复`() {
        val resync = KeyframeResync()
        assertTrue(resync.onKeyframeDropped(0))
        assertFalse("同一秒内第二条会变成上行风暴", resync.onKeyframeDropped(500))
        assertFalse(resync.onKeyframeDropped(999))
        assertTrue("满 1 秒可以再要一次", resync.onKeyframeDropped(1_000))
        assertEquals(2, resync.requestCount)
    }

    @Test
    fun `等 IDR 时第一次就要，之后每满一秒再要`() {
        val resync = KeyframeResync()
        assertTrue("新解码器等不起 3s 的 GOP，第一次必须立刻要", resync.whileWaitingForIdr(0))
        assertFalse(resync.whileWaitingForIdr(400))
        assertFalse(resync.whileWaitingForIdr(999))
        assertTrue(resync.whileWaitingForIdr(1_000))
        assertFalse(resync.whileWaitingForIdr(1_500))
        assertTrue(resync.whileWaitingForIdr(2_000))
        assertEquals(3, resync.requestCount)
    }

    @Test
    fun `两条触发路径共用一个限频窗口`() {
        val resync = KeyframeResync()
        assertTrue(resync.onKeyframeDropped(0))
        // 刚为丢帧要过一次，闸门这边不该立刻再发一条。
        assertFalse(resync.whileWaitingForIdr(300))
        assertTrue(resync.whileWaitingForIdr(1_000))
        assertFalse(resync.onKeyframeDropped(1_200))
    }

    @Test
    fun `窗口可以按调用方给的间隔调`() {
        // 间隔放大到 2s：证明限频不是写死 1s，而是真的按参数走。
        val resync = KeyframeResync(minIntervalMs = 2_000L, gopWaitMs = 2_000L)
        assertTrue(resync.onKeyframeDropped(0))
        assertFalse(resync.onKeyframeDropped(1_999))
        assertTrue(resync.onKeyframeDropped(2_000))
    }

    @Test
    fun `时钟回退不会卡死请求`() {
        // elapsedRealtime 不会回退，但假时钟/换基准时会；判据只看差值，回退后仍应可发。
        val resync = KeyframeResync()
        assertTrue(resync.onKeyframeDropped(10_000))
        assertTrue("差值算出来是负数，按「已经过期」处理", resync.onKeyframeDropped(0))
    }
}
