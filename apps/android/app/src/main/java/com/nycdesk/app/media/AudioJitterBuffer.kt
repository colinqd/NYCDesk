package com.nycdesk.app.media

/**
 * 音频抖动缓冲（纯 Kotlin，可 JVM 单测；NYCD-154）。
 *
 * 为什么必须有它：主控端收到的 AAC 帧经过 TCP/中继，到达时间既不均匀也不保证有序。
 * 直接"到一帧播一帧"的结果是每一帧都按网络抖动被拉伸/压缩，听起来是持续的噼啪声；
 * 而"攒够一段再播"如果攒得不对，要么延迟一路涨（越听越滞后），要么频繁欠载（断续）。
 *
 * 三条策略（每条都有用例钉住）：
 *  1. **目标水位** [targetMs]（默认 80 ms，落在需求给的 60–120 ms 区间中段）：开始播放前
 *     先攒到目标水位，之后按帧时长匀速取出。水位低于 60 ms 说明在欠载，低于 60 就补静音；
 *  2. **补静音而不是爆音**：序号跳空（丢包）时，如果还在正常水位以上就直接跳过缺口
 *     （不值得为一个 21ms 的洞插入延迟），水位不足时用静音帧补上缺口 —— 无论哪种，
 *     **绝不**把后一帧提前播（提前播就是音调抖动，比静音难听得多）；
 *  3. **上限 [maxMs]**（默认 120 ms）：水位超过上限说明链路变慢了，丢最旧的帧追到目标 ——
 *     宁可丢一点旧音频，也不要让延迟永久累积（那会变成"我说完三秒他才听到"）。
 *
 * 时间单位一律是毫秒，且**由调用方传入 nowMs**（不在这里读系统时钟）：抖动缓冲的
 * 全部判据才能被单测按确定的时间轴钉死，而不是靠 sleep 碰运气。
 *
 * 非线程安全：由播放线程独占地 push/poll。
 */
class AudioJitterBuffer(
    /** 开始播放前要攒到多少毫秒。需求给的区间是 60–120，默认取中段。 */
    val targetMs: Int = 80,
    /** 水位下限：低于它就补静音（而不是让播放线程空转）。 */
    val minMs: Int = 60,
    /** 水位上限：超过它丢最旧的帧。 */
    val maxMs: Int = 120,
) {
    /** 一帧 PCM（单声道 int16）及其时长。 */
    data class Frame(val seq: Long, val pcm: ShortArray, val durationMs: Int) {
        override fun equals(other: Any?): Boolean {
            if (this === other) return true
            if (other !is Frame) return false
            return seq == other.seq && durationMs == other.durationMs && pcm.contentEquals(other.pcm)
        }

        override fun hashCode(): Int = 31 * seq.hashCode() + durationMs * 31 + pcm.contentHashCode()
    }

    private val queue = ArrayDeque<Frame>()
    private var queuedMs = 0
    private var started = false
    private var expectedSeq = -1L
    private var nextDueMs = 0L
    private var lastFrameMs = 21

    // ---- 可观测的账（UI 与诊断读它们；也让用例能断言"补了几帧静音"）----
    /** 当前缓冲里有多少毫秒的音频（含补进去的静音帧）。 */
    var jitterMs: Int = 0
        private set
    /**
     * 最近一次 [poll] 交出的那一帧的序号；-1 = 这一拍交的是补的静音（或没有出帧）。
     *
     * 播放端用它对上"这一帧什么时候到的"，延迟分段才有起点。补静音必须报 -1：
     * 报上一帧的序号会让延迟算到一个根本不存在的包上，而且永远不会红。
     */
    var lastPolledSeq: Long = -1L
        private set
    /** 补静音的次数（每次补一帧）。 */
    var silenceFrames: Long = 0
        private set
    /** 序号跳空被**跳过**（水位足够，不补静音）的次数。 */
    var gapsSkipped: Long = 0
        private set
    /** 迟到（序号小于期望）被丢的帧数。 */
    var lateDropped: Long = 0
        private set
    /** 水位超过上限被丢的最旧帧数。 */
    var overflowDropped: Long = 0
        private set
    /** 取帧时还没到播放时间的次数（正常节流，不是错误）。 */
    var notDue: Long = 0
        private set

    /** 是否已经开始播放（攒够目标水位之后）。 */
    val playing: Boolean get() = started

    /**
     * 收一帧解码后的 PCM。[nowMs] 是到达时刻（同一条单调时钟）。
     *
     * @return 这一帧是否被接纳（false = 迟到/重复，已丢弃）
     */
    fun push(frame: Frame, nowMs: Long): Boolean {
        if (frame.durationMs <= 0 || frame.pcm.isEmpty()) {
            return false
        }
        lastFrameMs = frame.durationMs
        if (expectedSeq >= 0 && frame.seq < expectedSeq) {
            // 迟到帧：它该播的位置已经播过了。塞回去只会让后面的帧整体错位。
            ++lateDropped
            return false
        }
        if (expectedSeq < 0) {
            expectedSeq = frame.seq
            nextDueMs = nowMs + targetMs
        }
        if (frame.seq > expectedSeq) {
            val gap = frame.seq - expectedSeq
            if (queuedMs < minMs) {
                // 水位不足：缺口必须用静音补上，否则播放会提前（音调抖动）或直接欠载。
                var filled = 0L
                while (filled < gap) {
                    enqueue(Frame(expectedSeq + filled, ShortArray(frame.pcm.size), frame.durationMs))
                    ++silenceFrames
                    ++filled
                }
            } else {
                // 水位还够：直接跳过缺口，不为一个几十毫秒的洞再插一段静音。
                gapsSkipped += gap
            }
        }
        enqueue(frame)
        expectedSeq = frame.seq + 1
        // 上限：链路变慢时丢最旧的，把延迟拉回目标（不丢新帧 —— 旧音频已经过时）。
        while (queuedMs > maxMs && queue.size > 1) {
            val dropped = queue.removeFirst()
            queuedMs -= dropped.durationMs
            ++overflowDropped
        }
        jitterMs = queuedMs
        return true
    }

    /**
     * 到点就取下一帧。[nowMs] 是播放时刻。
     *
     * @return 该播的 PCM；null = 这一刻不该播（还没攒够 / 还没到点）
     */
    fun poll(nowMs: Long): ShortArray? {
        // 序号要跟着 PCM 一起交出去：播放端靠它把"这一帧是什么时候到的"对上，
        // 才能给出延迟分段。交出去的若是补的静音，序号必须是 -1（不是上一帧的），
        // 否则延迟会被算到一帧根本不存在的包上。
        lastPolledSeq = -1L
        if (!started) {
            if (queuedMs < targetMs || queue.isEmpty()) {
                return null
            }
            started = true
            nextDueMs = nowMs
        }
        if (nowMs < nextDueMs) {
            ++notDue
            return null
        }
        val frame = queue.removeFirstOrNull()
        if (frame == null) {
            // 欠载：按上一帧的节奏推进，并把这一个帧长的静音交出去。
            // 交静音而不是停写，是为了让 AudioTrack 的播放时钟保持连续（停写会让
            // 下一次写入从头对齐，听起来是"一顿一跳"）。
            nextDueMs += lastFrameMs
            ++silenceFrames
            jitterMs = queuedMs
            return ShortArray(lastFrameMs * SAMPLE_RATE / 1000)
        }
        queuedMs -= frame.durationMs
        nextDueMs += frame.durationMs
        jitterMs = queuedMs
        lastPolledSeq = frame.seq
        return frame.pcm
    }

    /** 会话结束/关开关：清空（延迟与水位都归零，下次重开重新攒）。 */
    fun reset() {
        queue.clear()
        queuedMs = 0
        jitterMs = 0
        started = false
        expectedSeq = -1
        nextDueMs = 0
    }

    private fun enqueue(frame: Frame) {
        queue.addLast(frame)
        queuedMs += frame.durationMs
    }

    companion object {
        /** 只有测试需要精确的静音长度；产品路径用 push 进来的帧长。 */
        const val SAMPLE_RATE = 48000
    }
}
