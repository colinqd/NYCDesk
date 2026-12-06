package com.nycdesk.server.core

import java.io.BufferedReader
import java.io.File
import java.io.InputStreamReader

/**
 * 一条被拉起的进程。
 *
 * 抽成接口的唯一理由是可测：「停止之后进程真的没了」这条判据只能在单测里用假进程断言，
 * 真进程要一台 Android 设备才起得来，那属于真机验收（DEFERRED）。
 */
interface ManagedProcess {
    val name: String
    val pid: Long

    fun isAlive(): Boolean

    /**
     * 先 SIGTERM（Go 侧三个入口都 `signal.Notify(SIGTERM)`，会停止 accept 但放完在飞的连接），
     * 宽限期过了还活着再走 [RuntimeProcessRunner] 给的强杀路径。返回是否在宽限期内自行退出。
     */
    fun stop(graceMs: Long = DEFAULT_GRACE_MS): Boolean

    companion object {
        const val DEFAULT_GRACE_MS = 3000L
    }
}

/** 进程输出与退出的去向（控制器同时收进日志与就绪判据）。 */
interface ProcessSink {
    fun line(source: String, text: String)

    fun exited(source: String, code: Int)
}

interface ProcessRunner {
    fun start(
        name: String,
        argv: List<String>,
        env: Map<String, String>,
        dir: File,
        sink: ProcessSink,
    ): ManagedProcess
}

/**
 * 真进程启动器。
 *
 * 为什么这里一行 `Process.isAlive()` / `waitFor(timeout)` / `destroyForcibly()` 都没有：
 * 那三个 API 都是 **API 26** 才进 Android 的，而本 APK 的 minSdk 是 21（老手机）。
 * 21 上能用的只有 `exitValue()`（抛 `IllegalThreadStateException` 表示还在跑）与 `destroy()`。
 * 强制杀死走构造参数注入：桌面 JVM 用 `destroyForcibly()`，Android 21-25 用
 * `android.os.Process.killProcess(pid)` —— 那需要 android.*，所以由 [ServerRuntime] 传进来，
 * 本文件保持纯 JVM，单测可以直接跑。
 */
class RuntimeProcessRunner(
    private val killHard: (Process) -> Unit = { process -> process.destroy() },
    private val pollMs: Long = 20,
) : ProcessRunner {
    override fun start(
        name: String,
        argv: List<String>,
        env: Map<String, String>,
        dir: File,
        sink: ProcessSink,
    ): ManagedProcess {
        val builder = ProcessBuilder(argv)
            .directory(dir)
            .redirectErrorStream(true)
        builder.environment().putAll(env)
        val process = builder.start()
        val managed = RuntimeProcess(name, process, killHard, pollMs)
        Thread({ pump(name, process, managed, sink) }, "nycdesk-$name-log").apply {
            isDaemon = true
            start()
        }
        return managed
    }

    private fun pump(name: String, process: Process, managed: RuntimeProcess, sink: ProcessSink) {
        try {
            BufferedReader(InputStreamReader(process.inputStream, Charsets.UTF_8)).useLines { lines ->
                for (line in lines) {
                    sink.line(name, line)
                }
            }
        } catch (error: Exception) {
            sink.line(name, "读取输出失败：${error.message}")
        }
        val code = try {
            process.waitFor()
        } catch (error: InterruptedException) {
            Thread.currentThread().interrupt()
            -1
        }
        managed.markExited()
        sink.exited(name, code)
    }

    private class RuntimeProcess(
        override val name: String,
        private val process: Process,
        private val killHard: (Process) -> Unit,
        private val pollMs: Long,
    ) : ManagedProcess {
        @Volatile
        private var finished = false

        override val pid: Long = ProcessIdent.pidOf(process)

        override fun isAlive(): Boolean = !finished && running()

        fun markExited() {
            finished = true
        }

        override fun stop(graceMs: Long): Boolean {
            if (!isAlive()) {
                return true
            }
            process.destroy()
            if (awaitExit(graceMs)) {
                finished = true
                return true
            }
            runCatching { killHard(process) }
            val exited = awaitExit(HARD_KILL_WAIT_MS)
            finished = true
            return exited
        }

        /** `exitValue()` 是 API 1 就有的：还在跑时抛 `IllegalThreadStateException`。 */
        private fun running(): Boolean = try {
            process.exitValue()
            false
        } catch (error: IllegalThreadStateException) {
            true
        } catch (error: Exception) {
            false
        }

        private fun awaitExit(timeoutMs: Long): Boolean {
            val deadline = System.nanoTime() + timeoutMs * 1_000_000L
            while (System.nanoTime() < deadline) {
                if (!running()) {
                    return true
                }
                try {
                    Thread.sleep(pollMs)
                } catch (error: InterruptedException) {
                    Thread.currentThread().interrupt()
                    return !running()
                }
            }
            return !running()
        }
    }

    private companion object {
        const val HARD_KILL_WAIT_MS = 2000L
    }
}

/**
 * 子进程 pid（只用于日志）。
 *
 * Android 的 `java.lang.Process` 没有 `pid()` 方法，但实现类里一直有个 `pid` 字段；
 * 反射拿一次，拿不到就报 -1 —— 为了日志里一个数字引入依赖不值得。
 */
internal object ProcessIdent {
    fun pidOf(process: Process): Long {
        runCatching {
            val field = process.javaClass.getDeclaredField("pid")
            field.isAccessible = true
            (field.get(process) as? Int)?.toLong()?.let { return it }
        }
        runCatching {
            val method = process.javaClass.getMethod("pid")
            (method.invoke(process) as? Long)?.let { return it }
        }
        return -1L
    }
}
