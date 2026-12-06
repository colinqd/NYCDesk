package com.nycdesk.server.core

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * 应用内的日志环形缓冲。
 *
 * 为什么要自己收日志：三个 Go 进程的 stdout/stderr 在手机上没有任何去处（没有 logcat 出口），
 * 而「启动失败/端口被占/证书不匹配」的现场只在它们的第一行日志里。把尾巴留在内存里，
 * 用户切回 App 就能看到，也能一键复制发给别人。
 *
 * 容量是**行数**，不是字节数：一条被截断的日志线常常是二进制垃圾或超长堆栈，
 * 单行超过 [MAX_LINE_CHARS] 会被截断，避免一行吃掉整个缓冲。
 *
 * 500 行（2026-12-06 起）是为「周期性掉线」留的取证窗：服务生命周期 + 三个组件的退出 +
 * 每 5 分钟一条心跳，500 行大约覆盖 30 小时，够用户第二天截图。
 */
class LogRing(
    val capacity: Int = DEFAULT_CAPACITY,
    private val clock: () -> Long = System::currentTimeMillis,
) {
    private val lock = Any()
    private val lines = ArrayDeque<String>()
    private val format = SimpleDateFormat("HH:mm:ss.SSS", Locale.US)

    fun append(source: String, text: String) {
        val line = text.trimEnd('\r', '\n')
        val clipped = if (line.length > MAX_LINE_CHARS) line.take(MAX_LINE_CHARS) + "…（已截断）" else line
        synchronized(lock) {
            lines.addLast("${format.format(Date(clock()))} [$source] $clipped")
            while (lines.size > capacity) {
                lines.removeFirst()
            }
        }
    }

    fun snapshot(): List<String> = synchronized(lock) { lines.toList() }

    /** 最后 [count] 行（日志尾巴，界面上显示的就是这段）。 */
    fun tail(count: Int = capacity): List<String> = synchronized(lock) {
        if (count >= lines.size) lines.toList() else lines.toList().subList(lines.size - count, lines.size)
    }

    fun asText(): String = snapshot().joinToString("\n")

    fun size(): Int = synchronized(lock) { lines.size }

    fun clear() = synchronized(lock) { lines.clear() }

    companion object {
        const val DEFAULT_CAPACITY = 500
        const val MAX_LINE_CHARS = 2000
    }
}
