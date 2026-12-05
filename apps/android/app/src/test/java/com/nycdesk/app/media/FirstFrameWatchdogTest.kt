package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 首帧兜底的节拍（NYCD-152）：解码器起来 1 秒还没有输出帧就主动要一颗 IDR。
 *
 * 现场（断开后第二次连接黑屏）：`收帧 30 · 首帧=无 · 解码器: 已启动 未上报` —— 帧在到，
 * 但一个 IDR 也没有。这条等待没有任何"丢了什么"可以当触发条件，只能按时间判。
 *
 * 断言口径：到点才发、每次到点只发一次、首帧之后不再发、重新启动解码器要重新计时。
 * 全部用假时钟驱动（`nowMs` 是入参），所以与真实节拍器/线程无关。
 */
class FirstFrameWatchdogTest {

    @Test
    fun `一秒内没到点不发`() {
        val dog = FirstFrameWatchdog()
        assertFalse("未武装时不该发", dog.poll(0))
        dog.onDecoderStarted(0)
        assertTrue(dog.isArmed)
        assertFalse("999ms 还不到点", dog.poll(999))
        assertEquals(0, dog.requests)
    }

    @Test
    fun `到点发一次，之后按 1s 2s 4s 8s 10s 退避`() {
        val dog = FirstFrameWatchdog()
        dog.onDecoderStarted(0)
        assertTrue("1_000ms 到点", dog.poll(1_000))
        assertEquals(1, dog.requests)
        // 同一拍里被问两次也只发一次（宿主闸门有 500ms 合并窗口，这里不该制造第二个请求）。
        assertFalse(dog.poll(1_000))
        assertFalse("下一次间隔 2s", dog.poll(2_999))
        assertTrue(dog.poll(3_000))
        assertFalse("下一次间隔 4s", dog.poll(6_999))
        assertTrue(dog.poll(7_000))
        assertFalse("下一次间隔 8s", dog.poll(14_999))
        assertTrue(dog.poll(15_000))
        assertFalse("之后封顶 10s", dog.poll(24_999))
        assertTrue(dog.poll(25_000))
        assertEquals(5, dog.requests)
    }

    /**
     * 84 秒黑屏的请求数必须是个位数到十几（现场 59 次）：每一次都往拥塞链路里塞一颗大 IDR。
     */
    @Test
    fun `84 秒黑屏不发几十次请求`() {
        val dog = FirstFrameWatchdog()
        dog.onDecoderStarted(0)
        var t = 0L
        while (t <= 84_000) {
            dog.poll(t)
            t += 100
        }
        assertTrue("84 秒发了 ${dog.requests} 次请求，退避没生效", dog.requests <= 12)
    }

    @Test
    fun `首帧上屏之后不再发`() {
        val dog = FirstFrameWatchdog()
        dog.onDecoderStarted(0)
        assertTrue(dog.poll(1_000))
        dog.onFirstFrame()
        assertFalse(dog.isArmed)
        assertFalse("已经有画面了，不许再骚扰对端", dog.poll(10_000))
        assertEquals(1, dog.requests)
    }

    @Test
    fun `每段会话重新计时，不沿用上一段的节拍`() {
        val dog = FirstFrameWatchdog()
        dog.onDecoderStarted(0)
        assertTrue(dog.poll(1_000))
        // 第二次连接（新解码器）：计时从此刻重新开始，上一场发过几次与它无关。
        dog.onDecoderStarted(5_000)
        assertEquals("新会话的计数从零开始", 0, dog.requests)
        assertFalse("新会话 5_999ms 还不到点", dog.poll(5_999))
        assertTrue("新会话 6_000ms 到点", dog.poll(6_000))
    }

    @Test
    fun `时钟回退只多等一个周期，不会提前发`() {
        val dog = FirstFrameWatchdog()
        dog.onDecoderStarted(10_000)
        // 单调时钟回退（换了计时基准）：此刻还没到点，不发；回退最多让它多等一个周期，
        // 不会变成"永远不发"（窗口是 1 秒级，不像 KeyframeResync 的长窗口需要把回退当过期）。
        assertFalse(dog.poll(9_000))
        assertEquals(0, dog.requests)
        assertTrue(dog.poll(11_000))
        assertFalse("发过一颗之后间隔翻倍", dog.poll(12_000))
        assertTrue(dog.poll(13_000))
    }
}
