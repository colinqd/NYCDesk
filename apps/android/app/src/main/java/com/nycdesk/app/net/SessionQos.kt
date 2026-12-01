package com.nycdesk.app.net

/**
 * `session.stats` 里被控端上报的 **QoS 五类计数**（schema_rev 20 追加的可选字段）。
 *
 * 为什么必须分开：用户评审原话是「禁止再合并成一个 dropped」。以前只有一个 `dropped_frames`，
 * 而「我们主动没发」（静止跳帧）、「编码器跟不上」（队列深度/编码耗时）、「链路丢了」、
 * 「接收侧自己丢了」四件事全混在一个数里，用户在面板上看到画面糊了根本判断不了是谁的问题。
 *
 * 口径纪律：
 *   - 全 0 且 [reported] 为 false = **老被控端没这些字段**，面板必须写「未上报」，
 *     不能写 0 —— 0 的意思是「一个都没丢」，两者完全不同；
 *   - `content_skip` / `tx_frames` 是累计值，其余是每秒增量，面板显示时按各自口径写清。
 */
data class SessionQos(
    val reported: Boolean = false,
    /** 采集侧实测帧率（静止判定之前）。 */
    val captureFps: Int = 0,
    /** 编码器实测提交帧率。 */
    val encoderSubmitFps: Int = 0,
    /** 编码耗时 p95（毫秒）。 */
    val encodeLatencyP95Ms: Int = 0,
    /** 已提交但尚未吐出包的帧数（编码器积压）。 */
    val encoderQueueDepth: Int = 0,
    /** 被控端实测发送码率。 */
    val encodedKbps: Int = 0,
    /** 累计被静止跳帧跳过的帧数（内容没变，被控端主动不发）。 */
    val contentSkip: Int = 0,
    /** 累计成功发出的帧数。 */
    val txFrames: Int = 0,
    /** 接收侧每秒收到的整帧数。 */
    val rxFrames: Int = 0,
    /** 接收侧每秒主动丢弃的残帧数（不是链路丢包）。 */
    val partialFrameDrops: Int = 0,
    /** 接收侧一帧整帧都没收到的时长（毫秒）。 */
    val idleMs: Int = 0,
) {
    companion object {
        private val FIELDS = arrayOf(
            "capture_fps", "encoder_submit_fps", "encode_latency_p95_ms", "encoder_queue_depth",
            "encoded_kbps", "content_skip", "tx_frames", "rx_frames", "partial_frame_drops",
            "idle_ms",
        )

        /**
         * 从 `session.stats` 的 body 取 QoS 计数。
         *
         * 字段是**可选**的：老被控端不发。这里用「body 里出现过任何一个 QoS 键」作为
         * [reported] 的判据，而不是「值非 0」—— 后者会把"真的全是 0"误判成"没上报"。
         */
        fun fromStatsBody(body: Map<String, Any?>): SessionQos {
            val reported = FIELDS.any { body.containsKey(it) }
            if (!reported) return SessionQos()
            return SessionQos(
                reported = true,
                captureFps = u16(body["capture_fps"]),
                encoderSubmitFps = u16(body["encoder_submit_fps"]),
                encodeLatencyP95Ms = u16(body["encode_latency_p95_ms"]),
                encoderQueueDepth = u32(body["encoder_queue_depth"]),
                encodedKbps = u32(body["encoded_kbps"]),
                contentSkip = u32(body["content_skip"]),
                txFrames = u32(body["tx_frames"]),
                rxFrames = u32(body["rx_frames"]),
                partialFrameDrops = u32(body["partial_frame_drops"]),
                idleMs = u32(body["idle_ms"]),
            )
        }

        private fun u16(value: Any?): Int = clamp(value, 65_535)

        private fun u32(value: Any?): Int = clamp(value, Int.MAX_VALUE)

        /** 刻意宽容：一个 `ClassCastException` 会让整条 stats 丢掉，面板就永远停在"未上报"。 */
        private fun clamp(value: Any?, max: Int): Int {
            val n = when (value) {
                is Int -> value.toLong()
                is Long -> value
                is Short -> value.toLong()
                is Byte -> value.toLong()
                is Double -> if (value.isFinite()) value.toLong() else 0L
                is Float -> if (value.isFinite()) value.toLong() else 0L
                is String -> value.toLongOrNull() ?: 0L
                else -> 0L
            }
            return when {
                n <= 0L -> 0
                n >= max.toLong() -> max
                else -> n.toInt()
            }
        }
    }
}
