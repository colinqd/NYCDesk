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
 *   * 解码闸门在等 IDR（新解码器 / 换 Surface / 一个 IDR 都还没到）→ 第一次就要
 *     （等不起 3s 的 GOP），之后按 1s→2s→4s→8s→10s 退避（每秒重问会把拥塞链路灌满）。
 *
 * 为什么不是「一丢帧就要」：丢 P 帧通常只坏一帧，靠后续参考帧就能恢复；每丢一帧都发请求
 * 会让弱网变成上行风暴，反过来把还没丢的 P 帧顶掉——修一个卡顿换一堆卡顿。
 */
class KeyframeResync(
    private val minIntervalMs: Long = DEFAULT_MIN_INTERVAL_MS,
    private val backoffBaseMs: Long = DEFAULT_BACKOFF_BASE_MS,
    private val backoffCapMs: Long = DEFAULT_BACKOFF_CAP_MS,
) {
    private var lastRequestMs: Long? = null
    private var requests: Int = 0

    /**
     * 「等 IDR」这条路的退避次数：1s → 2s → 4s → 8s → [backoffCapMs]。
     *
     * 为什么必须退避（2026-12-05 第二次现场）：中继 RTT 869 ms、6 Mbps 时，一颗 40–131 KB 的
     * IDR 自己就要 60–175 ms 传完；闸门每丢一个 delta 就调一次 `whileWaitingForIdr`，
     * 固定 1s 于是变成"每秒往一条已经拥塞的链路里再塞一颗大 IDR"——客户端 84 秒发了 59 次，
     * 宿主 `forced_idr=19`。请求不是补救的时候，它就成了放大器。
     * 退避的判据是**时间**（多久没人来要过就复位），不是"失败次数"：这条路上没有失败回执。
     */
    private var waitBackoff = 0

    /** 上一次**被问到**（不一定发了请求）的时刻：退避的复位看它，不看 [lastRequestMs]。 */
    private var lastAskMs: Long? = null

    /** 已发出的请求数（只进日志/取证，不进 UI：这是修复动作，不该变成用户的读数）。 */
    val requestCount: Int get() = requests

    /** 关键帧被丢：立刻要一个，受 [minIntervalMs] 限频。 */
    fun onKeyframeDropped(nowMs: Long): Boolean = requestDropped(nowMs)

    /**
     * 解码闸门在等 IDR：第一次立刻要，之后按 1s→2s→4s→8s→[backoffCapMs] 退避。
     *
     * 为什么退避而不是"每秒问一次"：见 [waitBackoff]。每多要一次就多一颗大 IDR 抢同一条
     * 拥塞链路的带宽，画面只会更晚出来。
     */
    fun whileWaitingForIdr(nowMs: Long): Boolean {
        val last = lastRequestMs
        // 超过 [RESTART_IDLE_MS] 没被问过 = 那段等待已经结束（画面好了、或会话换了），
        // 下一次等待从 1s 起算。判据必须是"多久没被问到"，不是"多久没发请求"——
        // 退避期间调用方每帧都在问，用后者会让每一次退避都被误判成新的一段等待。
        val asked = lastAskMs
        if (asked == null || nowMs - asked > RESTART_IDLE_MS || nowMs < asked) {
            waitBackoff = 0
        }
        lastAskMs = nowMs
        val due = backoffBaseMs shl waitBackoff.coerceAtMost(MAX_BACKOFF_SHIFT)
        val interval = due.coerceAtMost(backoffCapMs)
        if (last != null) {
            val elapsed = nowMs - last
            // 负差值 = 时钟回退或换了计时基准：按「已经过期」处理。否则一次回退会把请求
            // 永远闸在门外，画面再也等不到 IDR——这正是这道闸门唯一能造成的硬故障。
            if (elapsed >= 0 && elapsed < interval) return false
            waitBackoff = (waitBackoff + 1).coerceAtMost(MAX_BACKOFF_SHIFT)
        }
        lastRequestMs = nowMs
        requests++
        return true
    }

    /** 关键帧确实丢了（水位线越过 / 活过头）：立刻要一个，受 [minIntervalMs] 限频。 */
    private fun requestDropped(nowMs: Long): Boolean = requestIfDue(nowMs, minIntervalMs)

    private fun requestIfDue(nowMs: Long, intervalMs: Long): Boolean {
        val last = lastRequestMs
        if (last != null) {
            val elapsed = nowMs - last
            if (elapsed >= 0 && elapsed < intervalMs) return false
        }
        lastRequestMs = nowMs
        waitBackoff = 0
        requests++
        return true
    }

    companion object {
        /** 1 秒最多一次：丢帧风暴时不许把上行打满。 */
        const val DEFAULT_MIN_INTERVAL_MS = 1_000L

        /** 等 IDR 的首次重问间隔；之后每次翻倍，直到 [DEFAULT_BACKOFF_CAP_MS]。 */
        const val DEFAULT_BACKOFF_BASE_MS = 1_000L

        /** 退避上限 10s：再慢就等于放弃，而一条健康链路在 10s 内一定给得出下一颗 GOP 了。 */
        const val DEFAULT_BACKOFF_CAP_MS = 10_000L

        /**
         * 多久没人来要过就认为上一段等待结束、退避复位。
         *
         * 必须比 [DEFAULT_BACKOFF_CAP_MS] 大：退避到 10s 之后，调用方两次来问的间隔本身就是
         * 秒级到十秒级，拿 5s 当"没人问"会让每一次退避都被误判成新的一段等待（退避形同虚设）。
         */
        const val RESTART_IDLE_MS = 20_000L

        private const val MAX_BACKOFF_SHIFT = 8
    }
}
