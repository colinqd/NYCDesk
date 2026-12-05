package com.nycdesk.app.view

/**
 * 链路速率的滑动窗口（纯逻辑）：帧率与码率都从**同一条事件流**算出来。
 *
 * 为什么不用「累计帧数 / 会话时长」：用户看的是「现在流畅吗」。平均帧率在卡顿之后
 * 要几十秒才掉下来，而那正是他要判断的时刻。窗口固定 1 秒，读数就是最近这一秒。
 *
 * 为什么采样点由调用方给时间戳（而不是内部读钟）：纯函数才好测，而「1 秒窗口里
 * 到底算不算这一帧」这种边界，只能靠单测钉住。
 *
 * 窗口里只留 (时间, 字节数)：帧率要的是条数，码率要的是字节和，两者共用一份。
 */
class LinkRate(private val windowMs: Long = 1000) {
    private val samples = ArrayDeque<Sample>()

    /**
     * 会话里**第一条**样本的时刻（[reset] 清掉）。窗口跨度的基准。
     *
     * 为什么不能用"最早与最晚两条样本的差"当分母（2026-12-05 现场 `6000.0 fps`）：
     * 读线程卡了 2 秒之后一次处理完 6 帧，6 条样本的跨度是 **1ms**，于是 6/1ms = 6000 fps。
     * 分母必须是**一秒窗口本身**，会话不足一秒时才退回实际跨度 —— 那才是"最近一秒几帧"。
     */
    private var sessionStartMs = NO_TIME

    private class Sample(val atMs: Long, val bytes: Int)

    /** 记一帧。[atMs] 必须单调不减（调用方用同一个时钟，别混用墙钟与 elapsed）。 */
    fun sample(atMs: Long, bytes: Int) {
        if (sessionStartMs == NO_TIME) sessionStartMs = atMs
        samples.addLast(Sample(atMs, if (bytes > 0) bytes else 0))
        // 只清**窗口外**的样本；恰好落在窗口边界上的那条留着，否则「整 1 秒刚满」时会瞬时归零。
        while (samples.isNotEmpty() && atMs - samples.first().atMs > windowMs) {
            samples.removeFirst()
        }
    }

    /** 最近一个窗口内的帧数换算成每秒帧数。样本不足一秒时按实际跨度折算，避免开局虚高。 */
    fun fps(): Double {
        val span = spanMs() ?: return 0.0
        if (span <= 0) return 0.0
        return samples.size * 1000.0 / span
    }

    /** 最近一个窗口内的字节数换算成 kbit/s（bps/1000，与运维口径一致）。 */
    fun kbps(): Double {
        val span = spanMs() ?: return 0.0
        if (span <= 0) return 0.0
        var bytes = 0L
        for (s in samples) bytes += s.bytes
        return bytes * 8.0 / span  // 字节×8/毫秒 = kbit/s
    }

    /** 清空：会话断开或重建时不能把上一条会话的样本混进来。 */
    fun reset() {
        samples.clear()
        sessionStartMs = NO_TIME
    }

    /**
     * 分母：**一秒窗口本身**；会话还不满一秒时用"从会话第一帧到现在"的实际跨度。
     *
     * 只有 1 条样本时返回 null（读数是「还测不出来」，不是 0 fps 就是对的）。
     * 卡顿后一次补齐的一串帧跨度可能是 1ms，拿它当分母会印出 6000 fps（见 [sessionStartMs]）。
     */
    private fun spanMs(): Long? {
        if (samples.size < 2) return null
        val last = samples.last().atMs
        val sinceStart = last - sessionStartMs
        return sinceStart.coerceIn(1L, windowMs)
    }

    private companion object {
        const val NO_TIME = Long.MIN_VALUE
    }
}
