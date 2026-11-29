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

    private class Sample(val atMs: Long, val bytes: Int)

    /** 记一帧。[atMs] 必须单调不减（调用方用同一个时钟，别混用墙钟与 elapsed）。 */
    fun sample(atMs: Long, bytes: Int) {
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
    }

    /**
     * 窗口的实际跨度：从最早样本到现在。
     *
     * 只有 1 条样本时跨度为 0，此时返回 null（读数是「还测不出来」，不是 0 fps 就是对的）。
     */
    private fun spanMs(): Long? {
        if (samples.size < 2) return null
        return (samples.last().atMs - samples.first().atMs).coerceAtLeast(1)
    }
}
