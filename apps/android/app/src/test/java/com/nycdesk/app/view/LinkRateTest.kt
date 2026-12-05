package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 速率窗口的单测：用户看的是「现在流畅吗」，所以读数的口径必须是最近一秒，
 * 而不是会话平均值 —— 后者在卡顿之后要几十秒才掉下来。
 */
class LinkRateTest {

    @Test
    fun emptyWindowReadsZero() {
        val rate = LinkRate()
        assertEquals(0.0, rate.fps(), 0.001)
        assertEquals(0.0, rate.kbps(), 0.001)
    }

    @Test
    fun oneSecondOfThirtyFrames() {
        val rate = LinkRate()
        // 正好 1000ms 跨度里 30 帧，每帧 10 KB：帧率 30fps，码率 30×80kbit = 2400kbps。
        // 时间戳用整数摊到 0..1000，这样窗口跨度就是 1000ms（不是 966 那种略小于 1 秒的值）。
        for (i in 0 until 30) rate.sample(i * 1000L / 29, 10_000)
        assertTrue("fps=" + rate.fps(), rate.fps() in 29.5..30.5)
        assertTrue("kbps=" + rate.kbps(), rate.kbps() in 2380.0..2420.0)
    }

    @Test
    fun oldSamplesLeaveTheWindow() {
        val rate = LinkRate()
        // 前 2 秒猛推，后 2 秒没有帧：窗口只该看最近 1 秒 → 读数必须掉到 0。
        for (i in 0 until 60) rate.sample(i * 1000L / 30, 10_000)
        rate.sample(4000, 0)  // 4 秒后一条空采样（心跳式调用），把过期样本挤出去
        assertEquals(0.0, rate.fps(), 0.001)
    }

    @Test
    fun resetClearsWindow() {
        val rate = LinkRate()
        for (i in 0 until 30) rate.sample(i * 10L, 1000)
        rate.reset()
        assertEquals(0.0, rate.fps(), 0.001)
        assertEquals(0.0, rate.kbps(), 0.001)
    }

    @Test
    fun singleSampleIsNotEnoughToClaimRate() {
        val rate = LinkRate()
        rate.sample(1000, 5000)
        // 只有一条样本时跨度是 0：这时说「0 fps」比说「无穷大 fps」诚实。
        assertEquals(0.0, rate.fps(), 0.001)
    }
    /**
     * 读线程卡顿后的一串帧不许把帧率算成 `6000.0 fps`（2026-12-05 现场读数原文）。
     *
     * 现场：`画面 1920x1080 · 6000.0 fps · 6344 kbps`，同一时刻客户端在丢关键帧。
     * 6000 = 6 帧 / 1ms —— 分母取的是**两次采样之间的间隔**，于是"卡了 2 秒之后一次处理完
     * 6 帧"被读成 6000 fps。分母必须是一秒窗口本身（会话不足一秒时才用实际跨度）。
     */
    @Test
    fun burstAfterAStallIsNotSixThousandFps() {
        val rate = LinkRate()
        rate.sample(0, 10_000)
        // 2 秒没有帧（现场那一段），然后 6 帧在同一毫秒里补齐。
        for (i in 0 until 6) rate.sample(2_000, 10_000)
        assertTrue("fps=" + rate.fps(), rate.fps() in 5.5..6.5)
        // 同一份样本的码率也必须按一秒窗口算：6×80kbit / 1s = 480 kbps。
        assertTrue("kbps=" + rate.kbps(), rate.kbps() in 470.0..490.0)
    }

}
