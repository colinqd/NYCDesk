package com.nycdesk.app.net

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

/**
 * 几条**互斥的传输腿**同时开拨，谁先可用用谁；慢的那条立刻让位。
 *
 * 为什么要这一层（2026-12-07 现场，NYCD-167）：蜂窝网 + 信令模式，被控端只公布了局域网
 * 候选 `192.168.110.228:7812`。旧顺序是「直连拨到超时 → 才拨中继」，于是中继那条本来
 * 200 ms 就能接上的路，被一条**注定不通**的直连挡在后面：面板长时间停在
 * `正在建立会话通道：192.168.110.228:7812（直连）…`，用户等不到画面。
 *
 * 这里只做一件事：把"拨号"当成可以并行的动作。判定层（[CandidateRouting] / [SessionPath]）
 * 仍然决定**允许哪几条腿**；本层不猜可达性，只负责"同时开、先到先用、失败留原因"。
 *
 * 三条纪律（都是踩过的坑）：
 *   1. **慢腿要有让位窗口**：中继不是从 0 就开始拨，而是等 [Attempt.headStartMs]。同网段直连
 *      一个 RTT 就通，让位窗口内直连已经赢了 —— 此时那条睡着的腿醒来会看到"已经有人赢了"，
 *      **一个包都不发**。少了这一条，每次局域网连接都会在服务器上多挂一条半开的中继会话
 *      （被控端一次只服务一条会话，多出来的那条会被它当成失败会话记一笔）。
 *   2. **身份类失败立刻中止**（[isFatal]）：换一条腿它还会以同样的方式失败，而"用中继再试一次"
 *      会把「这台机器的身份变了」洗成「直连偶发不通」（NYCD-34 的老病）。
 *   3. **输的那条要关掉**：晚到的赢家由它自己的线程关（[close]），不留半开 socket 给对端
 *      的 accept 循环白等一个握手超时。
 *
 * 纯 Kotlin（只用 java.util.concurrent），JVM 单测直接跑；[nowMs] 可注入，计时断言不必等真时间。
 */
object PathRace {

    /** 互斥的传输腿。日志里用 [key]，与既有 `path=direct→relay` 同一套词。 */
    enum class Leg(val key: String) {
        /** UDP 打洞（同链路最好的一条路，NYCD-166）。 */
        Punch("punch"),
        Direct("direct"),
        Relay("relay"),
    }

    /**
     * 一条腿：什么时候开拨（[headStartMs]）、拨什么（[open]）。
     *
     * [open] 抛异常 = 这条腿不通（原因原样进 [Step]）；返回非空 `T` = 这条腿可用。
     */
    class Attempt<T>(
        val leg: Leg,
        val headStartMs: Long = 0,
        val open: () -> T,
    )

    /** 一条腿的一步（开拨 / 失败 / 让位），带相对开始的毫秒数：日志要能看出"谁等了谁"。 */
    data class Step(val leg: Leg, val atMs: Long, val event: String, val detail: String = "") {
        fun line(): String =
            "leg=${leg.key} at=${atMs}ms event=$event" + if (detail.isEmpty()) "" else " detail=$detail"
    }

    /** 赢的那条腿，以及这一局里每条腿走到了哪一步。 */
    class Won<T>(
        val leg: Leg,
        val value: T,
        val elapsedMs: Long,
        val steps: List<Step>,
    ) {
        fun step(leg: Leg): Step? = steps.lastOrNull { it.leg == leg }

        /** 一行可 grep 的事实：谁赢了、用了多久、每条腿走到哪。 */
        fun summary(): String =
            "path=raced winner=${leg.key} elapsed_ms=$elapsedMs " +
                steps.joinToString(" ") { it.line() }
    }

    /** 全部腿都不通：每条的原因都在 [steps] 里，[cause] 是最后一条失败（保留异常类型供上层分类）。 */
    class Failed(
        val steps: List<Step>,
        override val cause: Throwable,
    ) : Exception(
        "path=none reason=all-legs-failed " + steps.joinToString(" ") { it.line() },
        cause,
    )

    private sealed class Signal<out T> {
        class Ready<T>(val leg: Leg, val value: T) : Signal<T>()
        class Fatal(val error: Throwable) : Signal<Nothing>()
        object AllFailed : Signal<Nothing>()
    }

    /**
     * 同时开拨 [attempts]（按 [Attempt.headStartMs] 依次让位），返回先可用的那条。
     *
     * @param isFatal 这条失败是否"换路也没用"（身份/策略类）。true 会立刻中止整局。
     * @param close 关掉输了的那条腿的产物（晚到的赢家也会被它自己的线程关）。
     */
    fun <T : Any> run(
        attempts: List<Attempt<T>>,
        nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
        isFatal: (Throwable) -> Boolean = { false },
        close: (T) -> Unit = {},
    ): Won<T> {
        require(attempts.isNotEmpty()) { "PathRace 至少需要一条腿" }
        if (attempts.size == 1) return runSingle(attempts.first(), nowMs)

        val start = nowMs()
        val queue = LinkedBlockingQueue<Signal<T>>()
        val claimed = AtomicBoolean(false)
        val winner = AtomicReference<T?>()
        val steps = CopyOnWriteArrayList<Step>()
        val errors = ConcurrentHashMap<Leg, Throwable>()
        val pending = AtomicInteger(attempts.size)

        attempts.forEach { attempt ->
            Thread({
                try {
                    if (attempt.headStartMs > 0) {
                        try {
                            Thread.sleep(attempt.headStartMs)
                        } catch (_: InterruptedException) {
                            return@Thread
                        }
                    }
                    // 让位窗口内已经有人赢了：这条腿一个包都不发（见类注释第 1 条）。
                    if (claimed.get()) {
                        steps += Step(attempt.leg, nowMs() - start, "skipped")
                        return@Thread
                    }
                    steps += Step(attempt.leg, nowMs() - start, "started")
                    val value = attempt.open()
                    if (claimed.compareAndSet(false, true)) {
                        winner.set(value)
                        steps += Step(attempt.leg, nowMs() - start, "ready")
                        queue.put(Signal.Ready(attempt.leg, value))
                    } else {
                        steps += Step(attempt.leg, nowMs() - start, "abandoned")
                        runCatching { close(value) }
                    }
                } catch (e: Throwable) {
                    errors[attempt.leg] = e
                    steps += Step(attempt.leg, nowMs() - start, "failed", e.toString())
                    if (isFatal(e)) {
                        queue.put(Signal.Fatal(e))
                    } else if (pending.decrementAndGet() == 0) {
                        queue.put(Signal.AllFailed)
                    }
                }
            }, "path-race-${attempt.leg.key}").apply { isDaemon = true; start() }
        }

        return when (val signal = queue.take()) {
            is Signal.Ready -> Won(signal.leg, signal.value, nowMs() - start, steps.toList())
            is Signal.Fatal -> throw Failed(steps.toList(), signal.error)
            Signal.AllFailed -> throw Failed(
                steps.toList(),
                errors[attempts.last().leg] ?: errors.values.firstOrNull() ?: java.io.IOException("所有路径都不通"),
            )
        }
    }

    private fun <T : Any> runSingle(attempt: Attempt<T>, nowMs: () -> Long): Won<T> {
        val start = nowMs()
        return try {
            val value = attempt.open()
            Won(
                attempt.leg,
                value,
                nowMs() - start,
                listOf(Step(attempt.leg, nowMs() - start, "ready")),
            )
        } catch (e: Exception) {
            throw Failed(listOf(Step(attempt.leg, nowMs() - start, "failed", e.toString())), e)
        }
    }
}
