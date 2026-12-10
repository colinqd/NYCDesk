package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 播放端电平与延迟分位数（COL-230）。判据取值都按定义算，不靠"听起来对"。
 */
class AudioPeakTest {

    // 峰值与 RMS 的差就是「响度」判错的量级：这里用定义为基准算一遍，不靠听。
    private fun rmsDbfs(samples: ShortArray): Double {
        var sum = 0.0
        for (value in samples) sum += value.toDouble() * value.toDouble()
        return 20.0 * kotlin.math.log10(kotlin.math.sqrt(sum / samples.size) / 32767.0)
    }

    @Test
    fun `满刻度的峰值是 0 dBFS 而半幅正弦的峰值比 RMS 高 3 dB`() {
        // 32767 与 -32768 交替：峰值 = 满刻度（0 dBFS），方波的 RMS 也是满刻度。
        val square = ShortArray(64) { if (it % 2 == 0) 32767 else -32768 }
        assertEquals(0.0, pcmPeakDbfs(square), 0.05)
        assert(rmsDbfs(square) > -0.1)

        // 半幅正弦：峰值 -6 dBFS，RMS 再低约 3 dB —— 两个数必须分开，
        // 拿峰值当 RMS（或反过来）会把「响度」判断错 3 dB 以上。
        val sine = ShortArray(480) { i ->
            (16384.0 * kotlin.math.sin(2.0 * Math.PI * 1000.0 * i / 48000.0)).toInt().toShort()
        }
        assert(pcmPeakDbfs(sine) > -6.2 && pcmPeakDbfs(sine) < -5.8)
        assert(rmsDbfs(sine) > -9.3 && rmsDbfs(sine) < -8.7)
    }

    @Test
    fun `静音报地板而不是 0`() {
        assertEquals(SILENT_DBFS, pcmPeakDbfs(ShortArray(100)), 0.001)
        assertEquals(SILENT_DBFS, pcmPeakDbfs(ShortArray(0)), 0.001)
        // 最低位 1 远低于地板，也必须被夹到地板上，不许出现 -inf/NaN。
        val tiny = ShortArray(10) { 1 }
        val tinyDbfs = pcmPeakDbfs(tiny)
        assert(tinyDbfs > SILENT_DBFS && tinyDbfs < -80.0) {
            "最低位 1 应该是约 -90 dBFS，实际 $tinyDbfs"
        }
    }
}

class LatencyWindowTest {

    @Test
    fun `分位数按定义取且窗口有上限`() {
        val window = LatencyWindow(capacity = 10)
        assertEquals("没有样本时是 0，不伪造一个很快的数", 0, window.p50)
        for (ms in 1..100) {
            window.add(ms)
        }
        // 窗口只留最近 10 个（91..100）：p50 的秩 = 0.5×9 = 4.5，四舍五入取第 5 个 → 96。
        assertEquals(96, window.p50)
        assertEquals(100, window.p95)
    }

    @Test
    fun `负值被丢弃且 p95 大于等于 p50`() {
        val window = LatencyWindow(capacity = 8)
        window.add(-5)
        assertEquals("负值不占样本", 0, window.p50)
        listOf(10, 20, 30, 40, 200).forEach { window.add(it) }
        assert(window.p95 >= window.p50)
        assertEquals(30, window.p50)
        assertEquals(200, window.p95)
        window.clear()
        assertEquals(0, window.p50)
    }
}
