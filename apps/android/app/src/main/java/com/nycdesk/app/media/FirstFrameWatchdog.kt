package com.nycdesk.app.media

/**
 * 「解码器已经启动，却一帧都没解出来」的主动求 IDR 节拍（纯逻辑，假时钟可测）。
 *
 * 为什么需要它（2026-12-05 第三次现场，断开后第二次连接黑屏）：新会话的解码器是干净的
 * （没有参考帧），必须从 IDR 起解；而 `session.keyframe_request` 在本端只有两条触发路径 ——
 * 「换 Surface 且第一帧已经上过屏」与「解码闸门每丢一个 delta」。第二次连接时
 * `firstFrameRendered` 恰好是 false（新解码器、还没出过画面），第一条不成立；第二条依赖
 * **帧真的到了却被丢**（现场读数 `收帧 30 · 首帧=无` 说明确实有帧，但闸门等的是 keyframe
 * 标志，若对端首包里没有 IDR，闸门会一直等到放弃阈值）。两条都要求"已经发生了什么"，
 * 而这里要的是一条**以时间为判据**的兜底：1 秒还没有输出帧，就主动要一颗。
 *
 * 为什么不直接在 [KeyframeGate] 里做：闸门的判据是"这一帧是不是 IDR"，它看不见"时间过了
 * 多久"；而"等了 1 秒还没有画面"是宿主/会话层才有的时钟。两个判据各自单薄，合起来才覆盖
 * 「没帧」「有帧但没 IDR」「有 IDR 但解不出来」三种形态。
 *
 * 重问**必须退避**（2026-12-05 第二次现场）：中继 RTT 869 ms，一颗 IDR 40–131 KB 自己就要
 * 60–175 ms；固定每秒重问一次，等于每秒往一条已经拥塞的链路里再塞一颗大 IDR，画面只会更晚。
 * 现场 84 秒发了 59 次请求。节拍改成 1s → 2s → 4s → 8s → 封顶 10s：一条健康链路在 10 秒内
 * 一定给得出下一颗 GOP，比 10 秒还慢的链路也不是多要几颗就能救的。
 */
class FirstFrameWatchdog(
    private val firstIntervalMs: Long = DEFAULT_FIRST_INTERVAL_MS,
    private val backoffCapMs: Long = DEFAULT_BACKOFF_CAP_MS,
) {
    private var nextDueMs = NO_TIME
    private var armedAtMs = NO_TIME

    /** 下一次重问的退避档：1s → 2s → 4s → 8s → [backoffCapMs]。 */
    private var backoff = 0

    /** 已经发过几次（只进日志：这是修复动作，不该变成用户的读数）。 */
    var requests: Int = 0
        private set

    /** 正在等首帧（= 已经武装、还没被 [onFirstFrame] 停掉）。 */
    val isArmed: Boolean get() = nextDueMs != NO_TIME

    /**
     * 解码器（重新）启动：从现在起 [firstIntervalMs] 之后开始要 IDR。
     *
     * 每次启动都重新计时，而不是沿用上一段会话的节拍：新解码器是一条新的等待，上一段会话里
     * 已经发过多少次与它无关。
     */
    fun onDecoderStarted(nowMs: Long) {
        requests = 0
        backoff = 0
        nextDueMs = nowMs + firstIntervalMs
        armedAtMs = nowMs
    }

    /** 首帧上屏：撤掉这条兜底（之后再要 IDR 是别的问题：花屏、换 Surface）。 */
    fun onFirstFrame() {
        nextDueMs = NO_TIME
    }

    /** 首次等待起点（日志里给"等了多久"）；未武装时为 [NO_TIME]。 */
    val waitingSinceMs: Long get() = armedAtMs

    /**
     * 到点了吗？到点返回 true 并推进到下一次；否则 false。
     *
     * 时钟回退（负差值）按"到点"处理：一次回退若把节拍永远推到未来，画面就再也等不到
     * 恢复请求 —— 优先保证能恢复，宁可多发一颗。与 [KeyframeResync] 同一口径。
     */
    fun poll(nowMs: Long): Boolean {
        val due = nextDueMs
        if (due == NO_TIME) return false
        // 没到点就不发。时钟回退（nowMs < due）在这里只意味着多等最多一个周期：本类的窗口
        // 是 1 秒级，回退不会把它推到"永远"（[KeyframeResync] 那些长窗口才需要把回退当过期处理）。
        if (nowMs < due) return false
        requests++
        backoff = (backoff + 1).coerceAtMost(MAX_BACKOFF_SHIFT)
        nextDueMs = nowMs + minOf(firstIntervalMs shl backoff, backoffCapMs)
        return true
    }

    companion object {
        /** 未武装。用 -1 而不是 0：`nowMs` 可能是 0（假时钟从 0 起）。 */
        const val NO_TIME: Long = -1L

        /** 首帧等待 1 秒：局域网一颗 IDR 往返是百毫秒量级，1 秒还没出画面就是真的缺。 */
        const val DEFAULT_FIRST_INTERVAL_MS: Long = 1_000L

        /** 重问的退避上限 10 秒：与 [com.nycdesk.app.media.KeyframeResync] 同一上限。 */
        const val DEFAULT_BACKOFF_CAP_MS: Long = 10_000L

        private const val MAX_BACKOFF_SHIFT = 8
    }
}
