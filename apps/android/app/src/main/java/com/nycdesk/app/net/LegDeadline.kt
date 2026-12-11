package com.nycdesk.app.net

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/**
 * 一条"可能永远不回"的拨号动作的**硬截止**（COL-243）。
 *
 * 为什么需要它：打洞那条腿里串着四段各自有预算、合起来没有上限的动作 —— STUN 候选链、
 * 端点交换（信令往返，单次读就有 10 秒超时）、打洞状态机、可靠流首片。任何一段卡住，
 * 界面都只剩一句「正在尝试打洞」，而**没有任何一层**会替用户改拨中继：现场就这样一直转到
 * 用户放弃，宿主那边一秒都不会再收到包（连中继票都没人来取）。
 *
 * 判据只有一条：预算到点 = 这条腿没成。晚到的产物由 [close] 当场关掉，不留半开 socket
 * 给对端的 accept 循环白等一个握手超时（PathRace 里"输的那条要关掉"是同一条纪律）。
 */
object LegDeadline {

    /** 这条例外来自哪一条腿：界面按它说「卡在打洞还是打洞交接」，不许笼统一句超时。 */
    const val STAGE_CHANNEL = "channel"
    const val STAGE_PUNCH = "punch"
    const val STAGE_PUNCH_HANDOFF = "punch_handoff"

    /**
     * 超过预算没有结论。
     *
     * message 里的人读原因会直接进界面（`失败于：建立会话通道…` 下面那一行），所以它必须
     * 说清「是本端预算到点，不是 pin、不是对端拒绝」，并且带一个机器标记
     * （`reason=channel_deadline`）—— 上层按标记映射成独立文案，不再靠猜。
     */
    class Expired(val budgetMs: Long, val stage: String = STAGE_CHANNEL) : Exception(
        "会话通道超时：超过 ${budgetMs}ms 没有结果（stage=$stage reason=channel_deadline）",
    )

    /** 预算是按「前台时间」算的：每推进这么久核一次账（不靠中断唤醒）。 */
    private const val POLL_SLICE_MS = 50L

    /** 生产调用方用这一条：[clock] 默认取 [ActiveBudget]（由界面的 onStop / onStart 驱动）。 */
    fun <T> await(budgetMs: Long, stage: String, open: () -> T, close: (T) -> Unit): T =
        await(budgetMs, stage, open, close, ActiveBudget)

    /**
     * 在 [budgetMs] 内等 [open] 的结果；超时就抛 [Expired]。
     *
     * 预算是**活性预算**（COL-259）：按 [clock] 的「前台毫秒」记账，App 在后台时时钟停住。
     * 用户切走 6 秒再回来，不会把一次能成的握手判死；真正的死连接仍然在 5 秒前台时间内到点。
     * 默认 [ActiveBudget] 由 `MainActivity` 的 onStop/onStart 驱动；墙钟只在没有界面的调用方
     * （用例、纯网络层）里显式传入。
     *
     * 用独立的守护线程而不是中断：STUN 收包、TLS 读、信令读都在阻塞系统调用里，中断
     * 不会让它们提前返回（Android 上也拿不到可移植的行为）。守护线程 + 产物兜底关闭是
     * 唯一确定成立的做法。
     */
    fun <T> await(
        budgetMs: Long,
        stage: String,
        open: () -> T,
        close: (T) -> Unit,
        clock: ForegroundClock,
    ): T {
        val settled = CountDownLatch(1)
        val outcome = AtomicReference<Result<T>?>(null)
        val abandoned = AtomicBoolean(false)
        Thread({
            val result = runCatching(open)
            if (abandoned.get()) {
                result.getOrNull()?.let { runCatching { close(it) } }
                return@Thread
            }
            outcome.set(result)
            settled.countDown()
        }, "leg-deadline").apply { isDaemon = true }.start()
        val until = clock.nowMs() + budgetMs
        // 分片等：每一片只核一次「前台时间用掉多少」，所以后台那一段天然不计入。
        while (!settled.await(POLL_SLICE_MS, TimeUnit.MILLISECONDS)) {
            if (clock.nowMs() >= until) {
                abandoned.set(true)
                throw Expired(budgetMs, stage)
            }
        }
        return outcome.get()!!.getOrThrow()
    }
}
