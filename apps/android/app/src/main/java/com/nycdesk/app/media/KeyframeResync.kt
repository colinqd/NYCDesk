package com.nycdesk.app.media

/**
 * 「要不要向对端要一个 IDR」的判定 + 限频（纯 Kotlin，假时钟可测）。
 *
 * 为什么需要它：组帧器的超时判据放宽之后仍会偶发丢关键帧（2026-11-30 真机读数
 * `丢弃：超时 4 · 错片 0 · 流 0 · 溢出 0`），而丢了关键帧之后 App 只能干等下一个
 * GOP（被控端 3s），这段时间用户看到的就是画面卡住。协议里 `session.keyframe_request`
 * 早就有、被控端也会立刻强制一个 IDR（`host_runner.cpp` 的 `forced_keyframe_pending`），
 * 缺的只是「什么时候要、要几次」这一层判断。
 *
 * 两条触发路径共用同一个限频窗口，避免丢帧风暴时把上行打满：
 *   * 关键帧被丢（组帧器判超时）→ **立刻**要一个；
 *   * 解码闸门在等 IDR（新解码器 / 换 Surface）→ 第一次就要（等不起 3s 的 GOP），
 *     之后每满一个 [gopWaitMs] 还没等到再要。
 *
 * 为什么不是「一丢帧就要」：丢 P 帧通常只坏一帧，靠后续参考帧就能恢复；每丢一帧都发请求
 * 会让弱网变成上行风暴，反过来把还没丢的 P 帧顶掉——修一个卡顿换一堆卡顿。
 */
class KeyframeResync(
    private val minIntervalMs: Long = DEFAULT_MIN_INTERVAL_MS,
    private val gopWaitMs: Long = DEFAULT_GOP_WAIT_MS,
) {
    private var lastRequestMs: Long? = null
    private var requests: Int = 0

    /** 已发出的请求数（只进日志/取证，不进 UI：这是修复动作，不该变成用户的读数）。 */
    val requestCount: Int get() = requests

    /** 关键帧被丢：立刻要一个，受 [minIntervalMs] 限频。 */
    fun onKeyframeDropped(nowMs: Long): Boolean = requestIfDue(nowMs, minIntervalMs)

    /** 解码闸门在等 IDR：第一次就要，之后每满 [gopWaitMs] 再要一次。 */
    fun whileWaitingForIdr(nowMs: Long): Boolean = requestIfDue(nowMs, gopWaitMs)

    private fun requestIfDue(nowMs: Long, intervalMs: Long): Boolean {
        val last = lastRequestMs
        if (last != null) {
            val elapsed = nowMs - last
            // 负差值 = 时钟回退或换了计时基准：按「已经过期」处理。否则一次回退会把请求
            // 永远闸在门外，画面再也等不到 IDR——这正是这道闸门唯一能造成的硬故障。
            if (elapsed >= 0 && elapsed < intervalMs) return false
        }
        lastRequestMs = nowMs
        requests++
        return true
    }

    companion object {
        /** 1 秒最多一次：丢帧风暴时不许把上行打满。 */
        const val DEFAULT_MIN_INTERVAL_MS = 1_000L

        /** 等 IDR 的重问间隔：一个 GOP 量级（被控端 GOP 上限 3s，30fps 的 1s 更好）。 */
        const val DEFAULT_GOP_WAIT_MS = 1_000L
    }
}
