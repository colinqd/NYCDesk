package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「有点卡」要有数字（NYCD-263）：分位数、样本不足不给数、丢帧不编数。
 */
class LatencyMeterTest {

    @Test
    fun `成对提交与上屏得到分位数`() {
        val meter = LatencyMeter()
        for (i in 1..5) {
            meter.onSubmitted(1_000L * i)
            meter.onRendered(1_000L * i + 10L * i)
        }
        assertEquals(5, meter.samplesCount())
        val summary = meter.summary() ?: error("5 个样本必须给分位数")
        assertTrue("要写明 p50 与 p95：$summary", summary.contains("p50=") && summary.contains("p95="))
        assertTrue("要写明样本数：$summary", summary.contains("n=5"))
        // 样本 10/20/30/40/50ms：p50 落在 30ms，p95 落在 50ms。
        assertTrue("p50 必须是 30ms：$summary", summary.contains("p50=30ms"))
        assertTrue("p95 必须是 50ms：$summary", summary.contains("p95=50ms"))
    }

    @Test
    fun `样本不足五个不给分位数`() {
        val meter = LatencyMeter()
        repeat(4) { i ->
            meter.onSubmitted(i.toLong())
            meter.onRendered(1_000L)
        }
        assertNull("四个样本声称 p95 等于编数", meter.summary())
    }

    @Test
    fun `没有提交过的输出不许编出一个样本`() {
        val meter = LatencyMeter()
        meter.onRendered(5_000L)
        assertEquals(0, meter.samplesCount())
    }

    @Test
    fun `只提交不上屏时待配对的样本不会无限增长`() {
        val meter = LatencyMeter(window = 5)
        repeat(100) { i -> meter.onSubmitted(i.toLong()) }
        // 配对一次：取到的必须是最近那批之一（不是 100 个都在队列里）。
        meter.onRendered(1_000L)
        assertEquals(1, meter.samplesCount())
    }
}
