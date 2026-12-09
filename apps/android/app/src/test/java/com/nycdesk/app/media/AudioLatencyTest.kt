package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 端到端延迟分段（NYCD-198）：五段各自算得对、缺段时不许假装是 0。
 *
 * 时间全部由用例给。这几条正是"报告里那个数字能不能信"的判据 ——
 * 一段算错，用户看到的 `e2e≈` 就是一个既不能复现也不能反驳的数。
 */
class AudioLatencyTest {

    private fun trace(arrived: Long, decodeStart: Long, decoded: Long) =
        AudioLatency.Trace(arrived, decodeStart, decoded)

    @Test
    fun `五段各自算得对且合计等于各段之和`() {
        // 到达 1000 → 交给解码器 1002（排队 2）→ 解码完成 1013（解码 11）→ 播出 1090（抖动 77）
        val segments = AudioLatency.segments(
            trace = trace(1_000L, 1_002L, 1_013L),
            playedMs = 1_090L,
            playoutMs = 40,  // 设备缓冲里还有 40 ms
            rttMs = 60,      // 单向按 30 算
        )
        assertEquals(2, segments.decodeQueueMs)
        assertEquals(11, segments.decodeMs)
        assertEquals(77, segments.jitterMs)
        assertEquals(40, segments.playoutMs)
        assertEquals(30, segments.networkMs)
        assertEquals(2 + 11 + 77 + 40 + 30, segments.endToEndMs)
        assertTrue("五段都测到了才算完整", segments.complete)
        assertTrue(segments.describe().contains("e2e≈160ms"))
    }

    @Test
    fun `缺段时不给完整结论且不许把缺的写成负数或天文数字`() {
        // 抖动缓冲补出来的静音帧没有到达时刻（arrived = 0）：三段本地时刻全缺。
        val silence = AudioLatency.segments(
            trace = trace(0L, 0L, 0L),
            playedMs = 5_000L,
            playoutMs = 0,
            rttMs = 0,
        )
        assertEquals(0, silence.decodeQueueMs)
        assertEquals(0, silence.decodeMs)
        assertEquals(0, silence.jitterMs)
        assertEquals(0, silence.networkMs)
        assertFalse("rtt 未知 + 无时间戳，绝不能报成完整", silence.complete)
        assertTrue(silence.describe().contains("不完整"))

        // 时钟倒序（跨时钟相减）也要夹成 0，而不是负数把总时长拉小。
        val backwards = AudioLatency.segments(
            trace = trace(2_000L, 1_900L, 1_800L),
            playedMs = 1_700L,
            playoutMs = -5,
            rttMs = 1,
        )
        assertEquals(0, backwards.decodeQueueMs)
        assertEquals(0, backwards.decodeMs)
        assertEquals(0, backwards.jitterMs)
        assertEquals("负的设备缓冲按 0 报", 0, backwards.playoutMs)
        assertEquals("rtt=1 拆不出单向", 0, backwards.networkMs)
        assertEquals(0, backwards.endToEndMs)
        assertFalse(backwards.complete)
    }

    @Test
    fun `网络段只有 rtt 的一半且 rtt 未知时按未知报`() {
        val known = AudioLatency.segments(trace(1L, 2L, 3L), 10L, 5, 120)
        assertEquals(60, known.networkMs)
        // 只差网络段时，总时长仍然要给出来（用户至少知道本端贡献了多少）。
        val unknownNet = AudioLatency.segments(trace(1_000L, 1_001L, 1_002L), 1_010L, 0, 0)
        assertEquals(0, unknownNet.networkMs)
        assertEquals(1 + 1 + 8, unknownNet.endToEndMs)
        assertFalse(unknownNet.complete)
    }
}
