package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * `session.video_feedback`（id=25，schema_rev 18）的线格式单测。
 *
 * 为什么逐键断言而不是只断言"能解析"：对端的判别是**按键结构**做的
 * （native `protocol_dispatch.hpp:IsVideoFeedbackJson` 要求 `recv_bytes` + `interval_ms` 同现）。
 * 少一个键、键名拼错、或者把数字写成字符串，对端不会报错——它只会当成一条未知消息丢掉，
 * 表现为"被控端永远不自适应"，而任何一端都不会打一行错。
 */
class MsgVideoFeedbackTest {

    private fun body(json: String): Map<*, *> {
        val root = Json.parse(json) as? Map<*, *> ?: error("不是对象：$json")
        return root
    }

    @Test
    fun feedback_carriesExactlyTheContractKeys() {
        // schema_rev 20 起多了两个**可选**字段：`idle_ms` 与 `partial_frame_drops`。
        // 有了它们，被控端才能分清"我们没发"与"链路丢了"（2026-11-30 P0 的根因就在这一条）。
        // 契约键仍是 recv_bytes + interval_ms（对端按这两个键判别消息类型）。
        val map = body(Msg.videoFeedback(recvBytes = 12_345L, intervalMs = 1_004L,
            recvFrames = 30L, lostFrames = 2L, rttMs = 41, streamId = 0))
        assertEquals(
            setOf(
                "recv_bytes", "interval_ms", "recv_frames", "lost_frames", "rtt_ms", "stream_id",
                "idle_ms", "partial_frame_drops", "late_dropped",
            ),
            map.keys.map { it.toString() }.toSet(),
        )
        assertEquals(12_345L, (map["recv_bytes"] as Number).toLong())
        assertEquals(1_004L, (map["interval_ms"] as Number).toLong())
        assertEquals(30L, (map["recv_frames"] as Number).toLong())
        assertEquals(2L, (map["lost_frames"] as Number).toLong())
        assertEquals(41L, (map["rtt_ms"] as Number).toLong())
        assertEquals(0L, (map["stream_id"] as Number).toLong())
    }

    @Test
    fun feedback_isBareJsonWithoutEnvelope() {
        // 会话消息线上没有 {id, body} 信封（与 session.input 同一条通道）；多包一层对端认不出。
        val map = body(Msg.videoFeedback(1L, 1L, 1L, 0L))
        assertNull(map["id"])
        assertNull(map["body"])
    }

    @Test
    fun intervalZeroIsNeverEmitted() {
        // schema：interval_ms = 0 是非法样本，被控端必须忽略。写死 0 等于每秒白报一次
        // ——看着有反馈，实际一次也没进自适应。这里钉成"最小 1"。
        val map = body(Msg.videoFeedback(recvBytes = 0L, intervalMs = 0L,
            recvFrames = 0L, lostFrames = 0L))
        assertEquals(1L, (map["interval_ms"] as Number).toLong())
    }

    @Test
    fun negativeCountersAreClampedNotPassedThrough() {
        // 计数器回退（重连、组帧器 reset）会让差值变成负数；负的 recv_bytes 到了被控端
        // 会被当成超大无符号数（u64），一次就能把码率打到地板。
        val map = body(Msg.videoFeedback(recvBytes = -5L, intervalMs = 1_000L,
            recvFrames = -1L, lostFrames = -3L, rttMs = -7, streamId = -2))
        assertEquals(0L, (map["recv_bytes"] as Number).toLong())
        assertEquals(0L, (map["recv_frames"] as Number).toLong())
        assertEquals(0L, (map["lost_frames"] as Number).toLong())
        assertEquals(0L, (map["rtt_ms"] as Number).toLong())
        assertEquals(0L, (map["stream_id"] as Number).toLong())
    }

    @Test
    fun jsonIsSingleLineBecauseFramingIsOneMessagePerFrame() {
        // 帧格式是 [u32 LE 长度][payload]，payload 里出现换行本身没问题，
        // 但 NDJSON 口径下多行会被日志与抓包工具误读成多条消息。
        val json = Msg.videoFeedback(1L, 1L, 1L, 0L)
        assertTrue(json.none { it == '\n' })
    }
}
