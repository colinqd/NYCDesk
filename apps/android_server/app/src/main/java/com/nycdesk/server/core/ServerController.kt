package com.nycdesk.server.core

import java.io.File
import java.util.ArrayDeque
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong

/** 服务器的状态。界面只读这一个值。 */
sealed class ServerState {
    object Stopped : ServerState()
    data class Starting(val step: String) : ServerState()
    object Running : ServerState()
    object Stopping : ServerState()
    data class Failed(val message: String) : ServerState()

    fun label(): String = when (this) {
        is Stopped -> "已停止"
        is Starting -> "启动中（$step）"
        is Running -> "运行中"
        is Stopping -> "停止中"
        is Failed -> "已停止（$message）"
    }
}

/** 一次启动需要的全部输入（端口、命令行、环境变量、工作目录）。 */
data class ServerLaunch(
    val plan: LaunchPlan,
    val ports: ServerPorts,
    val ipv6: Boolean,
    val workDir: File,
    val env: Map<String, String>,
    val advertisedHost: String?,
)

sealed class StartOutcome {
    object Started : StartOutcome()

    /**
     * 启动过程中被 [ServerController.stop] 取消：已起的进程全部收掉，状态是 Stopped。
     *
     * 为什么不能并进 [Failed]：用户点了「停止」之后界面不该显示「已停止（…既没就绪也不在了）」，
     * 那会把一次正常的取消说成故障，也会让下一次启动前的状态判断误以为上次是失败。
     */
    object Cancelled : StartOutcome()

    /** 启动前就被拒（端口被占/配置不合法）：一个进程都没起。 */
    data class Rejected(val message: String, val conflicts: List<PortConflict> = emptyList()) : StartOutcome()

    /** 起了又倒下（进程退出/就绪超时）：已把起过的全部收掉。 */
    data class Failed(val message: String) : StartOutcome()
}

/**
 * 三条常驻进程的启动/停止/就绪判定。
 *
 * 为什么是「一个类管三条」而不是三个各自的状态机：它们是一条链——muxd 把 8443 拆给
 * signaling 与 relay，任何一个没起来整条都不可用。分开管会得到「信令在跑、入口没在跑」
 * 这种既不能说成功也不能说失败的状态，界面上无法给出一个动作。
 *
 * 停止顺序固定：**先 muxd**（不再接新连接），再 relay，最后 signaling；反过来会让入口在
 * 后端已经关掉之后还继续把新连接转过去，用户看到的是「连上了但立刻断」。
 */
class ServerController(
    private val runner: ProcessRunner,
    private val probe: PortProbe,
    private val log: LogRing,
    private val readyTimeoutMs: Long = DEFAULT_READY_TIMEOUT_MS,
) : ProcessSink {

    @Volatile
    var state: ServerState = ServerState.Stopped
        private set

    private val lock = Any()

    /**
     * 启停全周期互斥：start 与 stop 不并发改 running/monitors/state。
     *
     * 为什么不能只靠 [lock]：start 要等就绪行（最坏 3 × 8s），持 [lock] 会把界面读
     * [components] 一起卡住；而只查一次 `isRunning()` 再放锁，stop 就能在两步之间插进来，
     * 把 running/monitors 清掉后 start 继续拉起下一步 —— 留下占端口的孤儿 Go 进程。
     */
    private val lifecycle = Any()

    /**
     * 每次 [stop] 递增。start 在入口记下自己的代号，等待就绪时发现变了就立刻取消：
     * 停止不必等满 24s 的启动超时，也不会在 stop 之后继续拉起下一步。
     */
    private val stopGeneration = AtomicLong(0)

    private val running = LinkedHashMap<String, ManagedProcess>()
    private val monitors = ConcurrentHashMap<String, Monitor>()

    fun isRunning(): Boolean = synchronized(lock) {
        state is ServerState.Running || state is ServerState.Starting
    }

    /** 当前活着的进程名 → 是否存活（界面「三个组件」那一行读的就是它）。 */
    fun components(): Map<String, Boolean> = synchronized(lock) {
        running.mapValues { (_, process) -> process.isAlive() }
    }

    /**
     * 同步启动：返回时要么三件都在跑，要么一件都没在跑（失败路径会把已起的收掉）。
     * 调用方负责放到后台线程（起进程要几十到上百毫秒，主线程会被 ANR）。
     */
    fun start(launch: ServerLaunch): StartOutcome {
        synchronized(lifecycle) {
            val generation = stopGeneration.get()
            // 启动被 stop 取消：收掉已起的进程，状态回到 Stopped（不是 Failed）。
            fun cancelled(): StartOutcome {
                stopAll()
                synchronized(lock) { state = ServerState.Stopped }
                log.append(LOG_SOURCE_APP, "已停止（启动被取消）")
                return StartOutcome.Cancelled
            }
            synchronized(lock) {
                if (state is ServerState.Running || state is ServerState.Starting) {
                    return StartOutcome.Failed("服务器已经在运行（${state.label()}），先停止再启动")
                }
            }
            val ports = launch.ports
            log.append(LOG_SOURCE_APP, "启动：入口=${ports.entry} 信令=${ports.signaling} 中继=${ports.relay} STUN=${ports.stun}/udp")

            val conflicts = PortChecks.blocking(probe, ports, launch.ipv6)
            if (conflicts.isNotEmpty()) {
                val message = conflicts.joinToString("\n") { it.message() }
                fail(message)
                return StartOutcome.Rejected(message, conflicts)
            }
            PortChecks.warnings(probe, ports, launch.ipv6).forEach { log.append(LOG_SOURCE_APP, "注意：$it") }

            val steps = buildList {
                add(Step("signaling", launch.plan.signaling, READY_SIGNALING))
                // 中继是可选的：没配对外入口时它不启动（入口也不带 -relay），但服务器照样可用。
                launch.plan.relay?.let { add(Step("relay", it, READY_RELAY)) }
                add(Step("muxd", launch.plan.muxd, READY_MUXD))
            }
            for (step in steps) {
                if (stopGeneration.get() != generation) return cancelled()
                synchronized(lock) { state = ServerState.Starting(step.name) }
                val monitor = Monitor(step.name, step.readyToken)
                monitors[step.name] = monitor
                log.append(LOG_SOURCE_APP, "拉起 ${step.name}：${step.argv.joinToString(" ")}")
                val process = try {
                    runner.start(step.name, step.argv, launch.env, launch.workDir, this)
                } catch (error: Exception) {
                    val message = "${step.name} 起不来（${error.message ?: error.javaClass.simpleName}）：" +
                        "二进制缺失或不可执行，重新安装 App"
                    stopAll()
                    fail(message)
                    return StartOutcome.Failed(message)
                }
                synchronized(lock) { running[step.name] = process }
                val outcome = awaitReady(monitor, generation)
                if (stopGeneration.get() != generation) return cancelled()
                if (outcome != null) {
                    stopAll()
                    fail(outcome)
                    return StartOutcome.Failed(outcome)
                }
            }
            if (stopGeneration.get() != generation) return cancelled()
            synchronized(lock) { state = ServerState.Running }
            val relayLine = if (launch.plan.relayEnabled) {
                "中继下发地址 ${launch.plan.advertisedHost}:${launch.plan.advertisedPort}（入口已开 -relay → 127.0.0.1:${ports.relay}）"
            } else {
                "中继未启用（没有配置对外入口）"
            }
            log.append(
                LOG_SOURCE_APP,
                "运行中：入口 ${PortChecks.wildcardHost(launch.ipv6)}:${ports.entry}，$relayLine",
            )
            return StartOutcome.Started
        }
    }

    fun stop() {
        // 先递增代号再抢 lifecycle：正在 awaitReady 的 start 下一拍（≤50ms）就会看到并退出，
        // 不必等它把 3 步 × 8s 的超时走完。
        stopGeneration.incrementAndGet()
        synchronized(lifecycle) {
            synchronized(lock) {
                if (state is ServerState.Stopped) {
                    return
                }
                state = ServerState.Stopping
            }
            stopAll()
            synchronized(lock) { state = ServerState.Stopped }
            log.append(LOG_SOURCE_APP, "已停止")
        }
    }

    /** 就绪等待：返回 null 表示继续（就绪、或进程仍活着只是没打就绪行）。 */
    private fun awaitReady(monitor: Monitor, generation: Long): String? {
        val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(readyTimeoutMs)
        while (System.nanoTime() < deadline && monitor.ready.count > 0) {
            if (stopGeneration.get() != generation) return null
            monitor.ready.await(50, TimeUnit.MILLISECONDS)
        }
        if (stopGeneration.get() != generation) return null
        monitor.exitCode?.let { code ->
            return "${monitor.name} 启动即退出（code=$code）${monitor.tailHint()}"
        }
        if (monitor.ready.count > 0) {
            val alive = synchronized(lock) { running[monitor.name]?.isAlive() == true }
            if (!alive) {
                return "${monitor.name} 在 ${readyTimeoutMs}ms 内既没就绪也不在了${monitor.tailHint()}"
            }
            log.append(LOG_SOURCE_APP, "${monitor.name} 在 ${readyTimeoutMs}ms 内没有就绪行，进程仍在运行，继续")
        }
        return null
    }

    /** 一次运行里的进程与监视器快照：停止只收这一份，不误伤之后重新拉起的那一套。 */
    private data class RunSnapshot(
        val processes: List<Pair<String, ManagedProcess>>,
        val monitors: Map<String, Monitor>,
    )

    private fun snapshotRunLocked(): RunSnapshot = RunSnapshot(
        // 不一次性把 running 清空：`components()` 是界面与测试读的"现在谁还活着"，
        // 先清表再逐个停的那一瞬间会报"全都没在跑"，而进程其实还在——
        // 这正是「停止之后进程真的没了」那条用例抓到的竞态（2026-12-06）。
        running.entries.sortedBy { STOP_ORDER.indexOf(it.key) }.map { it.key to it.value },
        monitors.toMap(),
    )

    /** 收掉一份运行快照；不传 = 收当前 running 里的全部。 */
    private fun stopAll(snapshot: RunSnapshot? = null) {
        val run = snapshot ?: synchronized(lock) { snapshotRunLocked() }
        for ((name, process) in run.processes) {
            val exited = try {
                process.stop()
            } catch (error: Exception) {
                log.append(LOG_SOURCE_APP, "停止 ${process.name} 出错：${error.message}")
                false
            }
            log.append(
                LOG_SOURCE_APP,
                "event=component_stop name=${process.name} pid=${process.pid} " +
                    "graceful=$exited",
            )
            synchronized(lock) {
                if (running[name] === process) running.remove(name)
            }
        }
        for ((name, monitor) in run.monitors) {
            monitors.remove(name, monitor)
        }
    }

    private fun fail(message: String) {
        synchronized(lock) { state = ServerState.Failed(message) }
        log.append(LOG_SOURCE_APP, "失败：$message")
    }

    override fun line(source: String, text: String) {
        log.append(source, text)
        val monitor = monitors[source] ?: return
        monitor.remember(text)
        if (text.contains(monitor.readyToken)) {
            monitor.ready.countDown()
        }
    }

    override fun exited(source: String, code: Int) {
        val monitor = monitors[source]
        monitor?.let {
            it.exitCode = code
            it.ready.countDown()
        }
        // 每条退出都留一行带 exit= 的日志：「服务为什么掉了」的第一个判据就是它。
        log.append(LOG_SOURCE_APP, "event=component_exit name=$source exit=$code state=${state.label()}")
        val stale = synchronized(lock) {
            if (state !is ServerState.Running) return@synchronized null
            // 运行中突然少一件 = 整条链不可用。把剩下的收掉，不要让用户对着一个半死的
            // 服务器查客户端为什么连不上。
            val message = "$source 意外退出（code=$code）${monitor?.tailHint() ?: ""}"
            state = ServerState.Failed(message)
            log.append(LOG_SOURCE_APP, "失败：$message")
            snapshotRunLocked()
        } ?: return
        Thread({
            synchronized(lifecycle) { stopAll(stale) }
        }, "nycdesk-stop-after-exit").apply { isDaemon = true }.start()
    }

    private class Monitor(val name: String, val readyToken: String) {
        val ready = CountDownLatch(1)

        @Volatile
        var exitCode: Int? = null

        private val recent = ArrayDeque<String>()

        fun remember(line: String) = synchronized(recent) {
            recent.addLast(line)
            while (recent.size > TAIL_LINES) {
                recent.removeFirst()
            }
        }

        fun tailHint(): String = synchronized(recent) {
            if (recent.isEmpty()) "" else "。最后日志：" + recent.joinToString(" | ")
        }
    }

    private data class Step(val name: String, val argv: List<String>, val readyToken: String)

    private companion object {
        const val LOG_SOURCE_APP = "app"
        const val DEFAULT_READY_TIMEOUT_MS = 8000L
        const val TAIL_LINES = 3

        /** 三个入口各自打印的就绪行（见 server/signaling/internal/app/launch.go、muxdcmd、relay）。 */
        const val READY_SIGNALING = "ready="
        const val READY_RELAY = "event=relay_ready"
        const val READY_MUXD = "event=muxd_ready"

        /** 停止顺序：入口先停，后端后停。 */
        val STOP_ORDER = listOf("muxd", "relay", "signaling")
    }
}
