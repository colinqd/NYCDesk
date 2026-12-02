package com.nycdesk.app.view

/**
 * 可视区上报的节流器：只管时间，不管几何。
 *
 * 只做**尾沿防抖**（最后一次几何变化之后静默 [DEBOUNCE_MS] 才发）。为什么不做独立的上限
 * 频率：防抖本身已经把频率封在 1/300ms ≈ 3.3 Hz，低于 5 Hz 的要求 —— 再叠一层节流参数，
 * 那条判据永远不会先到期（实测两种写法在单测里跑出来的"等多久"逐毫秒相同），
 * 留着只会让人以为它在起作用。
 *
 * 为什么必须防抖：拖动/捏合途中每帧发一次 = 每帧换一次编码分辨率 + 每颗一颗 IDR，
 * 画面只会更抖；而用户松手前那一大串中间值没有一个是他想看的。
 *
 * 纯逻辑、零 `android.*`：JVM 单测直接把时钟往前推，把"捏合 30 次只发 1 次"钉死。
 */
class ViewportReporter(private val debounceMs: Long = DEBOUNCE_MS) {
    private var dirty = false
    private var lastEventMs = 0L

    /** 几何变了（手势结束 / 转屏 / 窗口尺寸变化）。重复调用只是把防抖窗口往后推。 */
    fun onEvent(nowMs: Long) {
        dirty = true
        lastEventMs = nowMs
    }

    /** 下一次该发的时刻距 [nowMs] 还有多少毫秒；-1 = 没有待发的请求。 */
    fun nextDueInMs(nowMs: Long): Long {
        if (!dirty) return -1L
        val wait = lastEventMs + debounceMs - nowMs
        return if (wait > 0L) wait else 0L
    }

    /**
     * 已经发出去了：清掉待发标记。
     *
     * 只在**真的发出**之后调用：调用方遇到"没有会话 / 通道已断"时不能记账，
     * 否则一次失败的上报会把下一次合法上报一并吞掉。
     */
    fun markSent() {
        dirty = false
    }

    /** 是否有还没发出去的请求（断线 / 退后台时用来决定要不要补一发）。 */
    val hasPending: Boolean get() = dirty

    companion object {
        /**
         * 静默窗口：300ms 是"手指已经离开屏幕"的量级。更短会在捏合的惯性尾巴里反复触发，
         * 更长则用户松手后要等肉眼可见的一段才变清晰。
         */
        const val DEBOUNCE_MS: Long = 300L
    }
}
