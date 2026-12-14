package com.nycdesk.app.media

/**
 * 帧在客户端「进解码队列 → 上屏」的耗时（NYCD-263 第三问：用户说画面「有点卡」）。
 *
 * 为什么只量客户端这一段：宿主的采集时间戳与手机不是同一个时钟源，两边相减会得到一个好看
 * 但无意义的数。两段分开报才对得上 —— 宿主「采集 → 发送」（宿主日志），这里「到达 → 上屏」。
 *
 * 判据：交付用的数字必须是**分位数**而不是平均值（卡顿是长尾，平均值会把它抹平），
 * 并且样本不足 5 个时不给数字（拿两三个样本声称 p95 等于编数）。
 */
class LatencyMeter(private val window: Int = 60) {

    private val pending = ArrayDeque<Long>()
    private val samples = ArrayDeque<Long>()

    /**
     * 一帧交给解码器（读取线程）。
     *
     * 三个方法分属两条线程（读取线程提交、解码线程配对与汇总），`ArrayDeque` 本身不是
     * 线程安全的 —— 不加锁会在「一边提交一边排序」时把队列弄坏，而它刚好只在
     * 卡顿时频繁发生。
     */
    @Synchronized
    fun onSubmitted(nowMs: Long) {
        pending.addLast(nowMs)
        // 解码器长期不出帧时 pending 会一直长：超出窗口的旧样本没有意义（那一帧要么已被丢弃，
        // 要么还排在很久以前），留着会把读数量成「越等越久」。
        while (pending.size > window * 4) pending.removeFirst()
    }

    /**
     * 一帧在解码前就被丢掉（等 IDR 的闸门、输入 buffer 不够）：把它那个提交时间也弹出去。
     *
     * 不弹的话配对会错位：下一帧上屏时拿到的是**更早那一帧**的提交时间，延迟被
     * 数成“越等越久”—— 而丢帧正发生在解码跟不上的时候，恰好是我们要诊断的那一种情形。
     */
    @Synchronized
    fun onDiscarded() {
        pending.removeFirstOrNull()
    }

    /** 一帧上屏（解码线程）。没有配对的提交时间时**不编数**，只丢一个样本。 */
    @Synchronized
    fun onRendered(nowMs: Long) {
        val submitted = pending.removeFirstOrNull() ?: return
        samples.addLast((nowMs - submitted).coerceAtLeast(0L))
        while (samples.size > window) samples.removeFirst()
    }

    @Synchronized
    fun samplesCount(): Int = samples.size

    /** `p50=41ms p95=120ms n=60`；样本不足时返回 null。 */
    @Synchronized
    fun summary(): String? {
        if (samples.size < MIN_SAMPLES) return null
        val sorted = samples.sorted()
        val p50 = sorted[(sorted.size * 50) / 100]
        val p95 = sorted[(sorted.size * 95) / 100]
        return "p50=${p50}ms p95=${p95}ms n=${sorted.size}"
    }

    /** 解码器重建 / 停流：旧队列里那些提交永远不会上屏了，一起丢。 */
    @Synchronized
    fun reset() {
        pending.clear()
        samples.clear()
    }

    companion object {
        /** 少于这么多样本不给分位数（见类说明）。 */
        const val MIN_SAMPLES = 5
    }
}
