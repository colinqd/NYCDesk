package com.nycdesk.app.media

/**
 * 端到端延迟的**分段**（NYCD-198）。
 *
 * 用户说「声音延迟大」时，一个总时长帮不上忙：可能卡在网络、可能卡在抖动缓冲、
 * 也可能卡在音频设备里那一截没人看的缓冲。这一层把这句抱怨拆成五段，每段都能指到
 * 一个具体的处置（换网络 / 调抖动水位 / 查设备缓冲）。
 *
 * 为什么是纯函数：这几段的算术（取整、负数夹零、缺段时不给总时长）全是判据，
 * 而它们要么在真机上不可重复，要么在真机上根本量不出来。放进 AudioPlayer 的线程循环里
 * 就只剩"听起来还行"这一种验收方式。
 *
 * 口径（三处容易写错）：
 *  1. **一段都没测到 ≠ 0 ms**。缺段的样本返回 `complete = false`，总时长按已知段之和给，
 *     UI 据此只说已知的部分；把缺段当 0 会让"没数据"看起来像"零延迟"。
 *  2. 网络段只能是 `rtt / 2`（本端估计，单向未知）。rtt = 0 表示还没测到，不是"零延迟"。
 *  3. 所有时间戳来自同一个单调时钟（`SystemClock.elapsedRealtime()`），跨时钟相减会得出
 *     负数或几小时的数，所以下面统一夹零，而不是"相信它不会发生"。
 */
object AudioLatency {

    /** 一帧 AAC 在播放端的三段本地时刻（毫秒，单调时钟；0 = 这一段没测到）。 */
    data class Trace(
        val arrivedMs: Long,
        val decodeStartMs: Long = 0,
        val decodedMs: Long = 0,
    )

    /**
     * 五段 + 合计。`endToEndMs` 是**估计值**：网络段只有 rtt/2，另外本端不知道被控端
     * 采到发出去用了多久（那一段在被控端的日志里，见宿主的 `audio_live enc_ms/queue_ms`）。
     */
    data class Segments(
        val decodeQueueMs: Int,
        val decodeMs: Int,
        val jitterMs: Int,
        val playoutMs: Int,
        val networkMs: Int,
        val endToEndMs: Int,
        val complete: Boolean,
    ) {
        /** 一行给日志/界面用；缺段时如实标注，不许把缺的写成 0。 */
        fun describe(): String {
            val net = if (networkMs > 0) "${networkMs}ms" else "未知"
            return "queue=${decodeQueueMs}ms decode=${decodeMs}ms jitter=${jitterMs}ms " +
                "playout=${playoutMs}ms net=$net e2e≈${endToEndMs}ms" +
                if (complete) "" else "（不完整）"
        }
    }

    /**
     * @param trace 这一帧的三段本地时刻
     * @param playedMs 真正写进音频设备的时刻
     * @param playoutMs 设备缓冲里还没播出去的时长（来自 AudioTrack 的播放头）
     * @param rttMs 本端估计的往返时延；0 = 未知
     */
    fun segments(trace: Trace, playedMs: Long, playoutMs: Int, rttMs: Int): Segments {
        val decodeQueue = span(trace.arrivedMs, trace.decodeStartMs)
        val decode = span(trace.decodeStartMs, trace.decodedMs)
        val jitter = span(trace.decodedMs, playedMs)
        val playout = playoutMs.coerceAtLeast(0)
        // rtt < 2 的估计算不上单向：1 ms 的往返拆成 0 或 1 ms 都是噪声，按"未知"报。
        val network = if (rttMs >= 2) rttMs / 2 else 0
        val complete = network > 0 && trace.arrivedMs > 0 && trace.decodeStartMs > 0 &&
            trace.decodedMs > 0
        return Segments(
            decodeQueueMs = decodeQueue,
            decodeMs = decode,
            jitterMs = jitter,
            playoutMs = playout,
            networkMs = network,
            endToEndMs = decodeQueue + decode + jitter + playout + network,
            complete = complete,
        )
    }

    /** 两个时刻之间的毫秒数；任一端缺失（<=0）或倒序一律回 0，不许回负数。 */
    private fun span(fromMs: Long, toMs: Long): Int {
        if (fromMs <= 0L || toMs <= 0L || toMs <= fromMs) {
            return 0
        }
        val delta = toMs - fromMs
        return if (delta > Int.MAX_VALUE) Int.MAX_VALUE else delta.toInt()
    }
}

/**
 * 最近 capacity 帧端到端延迟的 p50 / p95。取分位数而不是平均值：偶发几帧超大延迟才决定
 * 「卡不卡」，平均值会被正常帧稀释；满了丢最旧，口径描述的是「现在」。
 */
class LatencyWindow(private val capacity: Int = 120) {

    private val samples = ArrayDeque<Int>()

    fun add(ms: Int) {
        if (ms < 0) return
        samples.addLast(ms)
        while (samples.size > capacity) samples.removeFirst()
    }

    /** 没有样本回 0（0 = 还没有可说的数，不伪造一个「很快」）。 */
    val p50: Int get() = percentile(50)
    val p95: Int get() = percentile(95)
    fun clear() = samples.clear()

    private fun percentile(percent: Int): Int {
        if (samples.isEmpty()) return 0
        val sorted = samples.sorted()
        // 线性插值会给出小数毫秒，对「延迟」没有意义：四舍五入到整数。
        return sorted[Math.round(percent * (sorted.size - 1) / 100.0).toInt().coerceIn(0, sorted.size - 1)]
    }
}
