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
    fun `等 IDR 时第一次立刻要，之后的间隔只增不减`() {
        val resync = KeyframeResync()
        assertTrue("新解码器等不起 3s 的 GOP，第一次必须立刻要", resync.whileWaitingForIdr(0))
        assertFalse(resync.whileWaitingForIdr(400))
        assertFalse(resync.whileWaitingForIdr(999))
        assertTrue(resync.whileWaitingForIdr(1_000))
        // 第二次之后间隔翻倍（2s），所以 2_000 这个"一秒一次"的老节奏不再成立 —— 见退避用例。
        assertFalse(resync.whileWaitingForIdr(1_500))
        assertFalse(resync.whileWaitingForIdr(2_000))
        assertEquals(2, resync.requestCount)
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

    /**
     * 会话起步那一刻只要**一颗**（NYCD-157 的启动时延改动）。
     *
     * `startVideoDecoder` 在会话刚建好时要一颗、解码器创建时再要一颗、解码闸门每等一帧也要一次，
     * 三处都走 [KeyframeResync.whileWaitingForIdr]。同一秒里它们必须合并成一条请求：
     * 起步本来是为了抢在宿主 GOP 之前拿到画面，变成三颗 120 KB 的 IDR 就只会更慢。
     */
    @Test
    fun `会话起步要一颗，同一秒内的闸门与兜底请求合并`() {
        val resync = KeyframeResync()
        assertTrue("起步：解码器一建立就要", resync.whileWaitingForIdr(0))
        assertFalse("同一毫秒解码器创建时再要：合并", resync.whileWaitingForIdr(0))
        assertFalse("闸门第一个 delta 被丢时再要：合并", resync.whileWaitingForIdr(120))
        assertFalse("首帧兜底 1s 周期的第一拍：仍在 1s 窗口内", resync.whileWaitingForIdr(900))
        assertEquals("一秒之内只许发一颗", 1, resync.requestCount)
        assertTrue("满 1 秒才轮到第二颗（之后按退避）", resync.whileWaitingForIdr(1_000))
        assertEquals(2, resync.requestCount)
    }

    @Test
    fun `窗口可以按调用方给的间隔调`() {
        // 间隔放大到 2s：证明限频不是写死 1s，而是真的按参数走。
        val resync = KeyframeResync(minIntervalMs = 2_000L, backoffBaseMs = 2_000L)
        assertTrue(resync.onKeyframeDropped(0))
        assertFalse(resync.onKeyframeDropped(1_999))
        assertTrue(resync.onKeyframeDropped(2_000))
    }

    /**
     * 等 IDR 的重问必须**退避**（2026-12-05 现场：84 秒里发了 59 次 `reason=dropped`，
     * 宿主每次回一颗 40–131 KB 的 IDR，等于往已经拥塞的链路里继续加压）。
     *
     * 判据：第一次立刻要，之后 1s、2s、4s、8s、封顶 10s；84 秒黑屏不超过 12 次（现场 59 次）。
     */
    @Test
    fun `等 IDR 的重复请求按指数退避，不再每秒一次`() {
        val resync = KeyframeResync()
        assertTrue(resync.whileWaitingForIdr(0))
        assertFalse("1s 之内不再问", resync.whileWaitingForIdr(999))
        assertTrue(resync.whileWaitingForIdr(1_000))
        assertFalse("下一次间隔 2s", resync.whileWaitingForIdr(2_900))
        assertTrue(resync.whileWaitingForIdr(3_000))
        assertFalse("下一次间隔 4s", resync.whileWaitingForIdr(6_900))
        assertTrue(resync.whileWaitingForIdr(7_000))
        assertFalse("下一次间隔 8s", resync.whileWaitingForIdr(14_900))
        assertTrue(resync.whileWaitingForIdr(15_000))
        assertFalse("之后封顶 10s", resync.whileWaitingForIdr(24_900))
        assertTrue(resync.whileWaitingForIdr(25_000))

        // 84 秒黑屏：从 0 到 84s 每 100ms 问一次，请求数必须是个位数（现场是 59 次）。
        val black = KeyframeResync()
        var t = 0L
        while (t <= 84_000) {
            black.whileWaitingForIdr(t)
            t += 100
        }
        assertTrue("84 秒黑屏请求 ${black.requestCount} 次，退避没生效", black.requestCount <= 12)
    }

    @Test
    fun `时钟回退不会卡死请求`() {
        // elapsedRealtime 不会回退，但假时钟/换基准时会；判据只看差值，回退后仍应可发。
        val resync = KeyframeResync()
        assertTrue(resync.onKeyframeDropped(10_000))
        assertTrue("差值算出来是负数，按「已经过期」处理", resync.onKeyframeDropped(0))
    }
}
