package com.nycdesk.app.net

/**
 * 「活性预算」的时钟：**只有 App 处于前台时才推进**（COL-259，Captain 2026-12-11 定的口径）。
 *
 * 为什么要它：握手那条腿的预算是**本端**的 5 秒（`SessionChannel.PUNCH_HANDOFF_MS`），但用户
 * 切到别的 App 时，这段墙钟时间并不代表「对端没回应」——它代表「本端没在跑」。用墙钟算账，
 * 一次本来能成的握手会被判死；而把 5 秒放大又会掩盖真正的死连接。
 *
 * 所以计时改成累计「前台毫秒」：后台期间时钟停住，回到前台从剩余额度继续。真正的死连接仍然
 * 在 5 秒前台时间内被同一个判据发现。
 *
 * 纯 Kotlin（不碰 android.*）：`MainActivity` 在 onStop/onStart 里 [pause]/[resume]，
 * 判据本身可以在 JVM 单测里用假的 [ForegroundClock] 构造。
 */
interface ForegroundClock {
    /** 单调不减的「前台毫秒」。App 在后台时它停住（不倒退、不前进）。 */
    fun nowMs(): Long
}

/** 墙钟：没有 Activity 的调用方（纯网络层用例、CLI 侧）用它，行为与改造前一致。 */
object WallClock : ForegroundClock {
    override fun nowMs(): Long = System.nanoTime() / 1_000_000L
}

/**
 * 进程级的「前台毫秒」计数器（`ForegroundClock` 的生产实现）。
 *
 * 用 `System.nanoTime` 而不是 `System.currentTimeMillis`：预算要的是经过多久，不是此刻几号；
 * 用户可以改系统时间，改完之后 `currentTimeMillis` 会跳，预算是安全的、不该跟着跳。
 */
object ActiveBudget : ForegroundClock {

    private var paused = false
    private var pausedAtNs = 0L
    private var pausedTotalNs = 0L

    /** 界面切到后台（onStop）：时钟从这一刻起停住。重复调用无副作用。 */
    @Synchronized
    fun pause() {
        if (paused) return
        paused = true
        pausedAtNs = System.nanoTime()
    }

    /** 界面回到前台（onStart）：把刚才停住的那一段整体扣掉。重复调用无副作用。 */
    @Synchronized
    fun resume() {
        if (!paused) return
        pausedTotalNs += System.nanoTime() - pausedAtNs
        paused = false
    }

    /**
     * 暂停期间返回**冻结值**（不是「先涨着、回来再扣」）：等待方每 50ms 读一次，若暂停时它还在涨，
     * 后台那段就会把预算算满，这道活性预算就白做了。
     */
    @Synchronized
    override fun nowMs(): Long =
        if (paused) {
            (pausedAtNs - pausedTotalNs) / 1_000_000L
        } else {
            (System.nanoTime() - pausedTotalNs) / 1_000_000L
        }
}
