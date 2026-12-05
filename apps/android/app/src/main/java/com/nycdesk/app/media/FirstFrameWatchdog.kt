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
 * [firstIntervalMs] 与 [repeatIntervalMs] 都给 1 秒：一颗 IDR 的往返通常是几百毫秒，
 * 重问得比它更勤只会让上行与编码器预算互相抵消（宿主的闸门也在 1 秒量级上合并）。
 */
class FirstFrameWatchdog(
    private val firstIntervalMs: Long = DEFAULT_FIRST_INTERVAL_MS,
    private val repeatIntervalMs: Long = DEFAULT_REPEAT_INTERVAL_MS,
) {
    private var nextDueMs = NO_TIME
    private var armedAtMs = NO_TIME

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
        nextDueMs = nowMs + repeatIntervalMs
        return true
    }

    companion object {
        /** 未武装。用 -1 而不是 0：`nowMs` 可能是 0（假时钟从 0 起）。 */
        const val NO_TIME: Long = -1L

        /** 首帧等待 1 秒：局域网一颗 IDR 往返是百毫秒量级，1 秒还没出画面就是真的缺。 */
        const val DEFAULT_FIRST_INTERVAL_MS: Long = 1_000L

        /** 重问 1 秒一次：与宿主闸门的合并窗口同量级。 */
        const val DEFAULT_REPEAT_INTERVAL_MS: Long = 1_000L
    }
}
