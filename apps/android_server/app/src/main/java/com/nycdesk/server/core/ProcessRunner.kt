package com.nycdesk.server.core

import java.io.BufferedReader
import java.io.File
import java.io.InputStreamReader
import java.util.concurrent.TimeUnit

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
     * 宽限期过了还活着再 SIGKILL。返回是否在宽限期内自行退出。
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

class RuntimeProcessRunner : ProcessRunner {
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
        Thread({ pump(name, process, sink) }, "nycdesk-$name-log").apply {
            isDaemon = true
            start()
        }
        return RuntimeProcess(name, process)
    }

    private fun pump(name: String, process: Process, sink: ProcessSink) {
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
        sink.exited(name, code)
    }

    private class RuntimeProcess(override val name: String, private val process: Process) : ManagedProcess {
        // Android 的 java.lang.Process 没有 pid()（那是桌面 OpenJDK 的进程接口），
        // 反射拿一次，拿不到就报 -1：pid 只用于日志，不值得为它引入别的依赖。
        override val pid: Long = runCatching {
            (process.javaClass.getMethod("pid").invoke(process) as? Long) ?: -1L
        }.getOrDefault(-1L)

        override fun isAlive(): Boolean = process.isAlive

        override fun stop(graceMs: Long): Boolean {
            if (!process.isAlive) {
                return true
            }
            process.destroy()
            if (process.waitFor(graceMs, TimeUnit.MILLISECONDS)) {
                return true
            }
            process.destroyForcibly()
            process.waitFor(2000, TimeUnit.MILLISECONDS)
            return !process.isAlive
        }
    }
}
