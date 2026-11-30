package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * `session.stats` 的 target_* 解析（schema_rev 18）。
 *
 * 这一层的价值全在"读数是 0 还是没启用"上：老被控端不发这几个字段，新被控端在自适应
 * 真启用前也发 0。两种情况的界面都必须写「未启用」，绝不能把 0 印成「目标码率 0 kbps」。
 */
class SessionTargetsTest {

    @Test
    fun parsesAllFourTargets() {
        val t = SessionTargets.fromStatsBody(
            mapOf(
                "fps" to 15L,
                "bitrate_kbps" to 14_000L,
                "target_kbps" to 1_434L,
                "target_fps" to 15L,
                "target_width" to 1_280L,
                "target_height" to 720L,
            ),
        )
        assertEquals(1_434, t.kbps)
        assertEquals(15, t.fps)
        assertEquals(1_280, t.width)
        assertEquals(720, t.height)
        assertTrue(t.active)
    }

    @Test
    fun missingTargetsMeanNotAdaptive() {
        // 老被控端（rev 17 及以前）的 stats 只有 fps/bitrate_kbps，一个 target_* 都没有。
        val t = SessionTargets.fromStatsBody(mapOf("fps" to 30L, "bitrate_kbps" to 8_000L))
        assertEquals(SessionTargets(), t)
        assertFalse(t.active)
    }

    @Test
    fun zeroTargetsMeanNotAdaptive() {
        // 新被控端在收到第一条反馈之前会把目标留在 0（"还没算"而不是"要发零字节"）。
        val t = SessionTargets.fromStatsBody(
            mapOf("target_kbps" to 0L, "target_fps" to 0L, "target_width" to 0L, "target_height" to 0L),
        )
        assertFalse(t.active)
    }

    @Test
    fun toleratesMixedNumericRepresentations() {
        // wire 上同一字段可能被写成 Int / Double / String；一次 ClassCastException 就会把
        // 整条控制消息丢掉，代价是面板永远显示"未启用"。这里钉住宽容取值。
        val t = SessionTargets.fromStatsBody(
            mapOf(
                "target_kbps" to 1_434,          // Int
                "target_fps" to 15.0,            // Double
                "target_width" to "1280",        // String
                "target_height" to 720L,         // Long
            ),
        )
        assertEquals(1_434, t.kbps)
        assertEquals(15, t.fps)
        assertEquals(1_280, t.width)
        assertEquals(720, t.height)
    }

    @Test
    fun clampsOutOfRangeAndGarbage() {
        // u16 字段超范围必须夹住：真把它转成 Int 再塞进界面，用户会看到"目标分辨率 999999×x"，
        // 而真正的可能性只有"被控端算错了"——这类数字必须夹到协议范围里。
        val t = SessionTargets.fromStatsBody(
            mapOf(
                "target_kbps" to -1L,
                "target_fps" to 70_000L,
                "target_width" to 70_000L,
                "target_height" to "abc",
            ),
        )
        assertEquals(0, t.kbps)
        assertEquals(65_535, t.fps)
        assertEquals(65_535, t.width)
        assertEquals(0, t.height)
    }

    @Test
    fun nanAndInfinityBecomeZero() {
        val t = SessionTargets.fromStatsBody(
            mapOf("target_kbps" to Double.NaN, "target_fps" to Double.POSITIVE_INFINITY),
        )
        assertEquals(0, t.kbps)
        assertEquals(0, t.fps)
    }
}
