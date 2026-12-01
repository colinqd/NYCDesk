package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * QoS 五类计数的解析（schema_rev 20 追加的可选字段）。
 *
 * 两条纪律被单独钉住：
 *   1. **字段缺席 ≠ 全 0**：老被控端不发这些键，面板必须能说「未上报」；
 *      用「值非 0」判上报会把"真的全是 0"误判成"没上报"，用户就看不到"一个都没丢"这个答案。
 *   2. 宽容类型：wire 上数字可能是 Int/Long/Double 甚至字符串，一个 ClassCastException
 *      会让整条 stats 丢掉，面板永远停在旧值。
 */
class SessionQosTest {

    @Test
    fun absentFieldsMeanNotReported() {
        val qos = SessionQos.fromStatsBody(
            mapOf("fps" to 30, "bitrate_kbps" to 1200, "target_kbps" to 1200),
        )
        assertFalse(qos.reported)
        assertEquals(0, qos.captureFps)
    }

    @Test
    fun allZeroButPresentMeansReported() {
        val qos = SessionQos.fromStatsBody(mapOf("partial_frame_drops" to 0, "idle_ms" to 0))
        assertTrue(qos.reported)
        assertEquals(0, qos.partialFrameDrops)
    }

    @Test
    fun valuesAreClampedNotThrown() {
        val qos = SessionQos.fromStatsBody(
            mapOf(
                "capture_fps" to 30.0,
                "encoder_submit_fps" to "29",
                "content_skip" to 900L,
                "tx_frames" to -5,
                "encode_latency_p95_ms" to 1e9,
                "idle_ms" to 400,
            ),
        )
        assertTrue(qos.reported)
        assertEquals(30, qos.captureFps)
        assertEquals(29, qos.encoderSubmitFps)
        assertEquals(900, qos.contentSkip)
        assertEquals(0, qos.txFrames)
        assertEquals(65_535, qos.encodeLatencyP95Ms)
        assertEquals(400, qos.idleMs)
    }

    @Test
    fun floorKbpsIsParsedFromTargets() {
        val targets = SessionTargets.fromStatsBody(
            mapOf("target_kbps" to 1200, "target_fps" to 30, "adaptive_floor_kbps" to 1200),
        )
        assertEquals(1200, targets.floorKbps)
        assertTrue(targets.active)
    }
}
