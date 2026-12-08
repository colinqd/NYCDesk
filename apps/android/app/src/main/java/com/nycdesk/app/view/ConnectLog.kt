package com.nycdesk.app.view

import java.util.ArrayDeque
import java.util.Calendar
import java.util.Locale
import java.util.TimeZone

/**
 * 连接日志的环形缓冲（规格 §3 `log-box`：默认收起，展开后等宽可滚动）。
 *
 * 为什么 App 里要自己留一份：日志一直只写 logcat，而用户手里没有 logcat —— 现场出问题时
 * 「刚才那一步到底做了什么」只能靠复述。这一份只记**用户下一步要判断的事**（走了哪条路、
 * 卡在哪一级、错误原文），不复制调试噪声；上限固定，内存不会随会话变长。
 *
 * 纯 Kotlin（时钟从参数进来），JVM 单测直接跑。见 [ConnectLogTest]。
 */
class ConnectLog(private val limit: Int = DEFAULT_LIMIT) {

    init {
        require(limit > 0) { "日志上限必须为正数：$limit" }
    }

    data class Line(val atMs: Long, val text: String)

    private val lines = ArrayDeque<Line>()

    /** 追加一行；超过上限时丢最旧的一行（会话可以很长，界面只要最近的一段）。 */
    fun add(text: String, atMs: Long = System.currentTimeMillis()): Line {
        val line = Line(atMs, text.trim())
        lines.addLast(line)
        while (lines.size > limit) lines.removeFirst()
        return line
    }

    fun lines(): List<Line> = lines.toList()

    fun isEmpty(): Boolean = lines.isEmpty()

    fun clear() = lines.clear()

    /** 展开后的正文：`HH:mm:ss  文本`，一行一条；空的时候也要有一句能照做的话。 */
    fun text(zone: TimeZone = TimeZone.getDefault()): String {
        if (lines.isEmpty()) return EMPTY
        return lines.joinToString("\n") { clock(it.atMs, zone) + "  " + it.text }
    }

    companion object {
        const val DEFAULT_LIMIT = 80

        const val EMPTY = "还没有记录。连接、断开、失败都会记在这里（不写 logcat）。"

        /** `HH:mm:ss`。用 [Calendar] 而不是 `java.time`：minSdk 24，`LocalTime` 要 API 26。 */
        fun clock(atMs: Long, zone: TimeZone): String {
            val calendar = Calendar.getInstance(zone).apply { timeInMillis = atMs }
            return String.format(
                Locale.US,
                "%02d:%02d:%02d",
                calendar.get(Calendar.HOUR_OF_DAY),
                calendar.get(Calendar.MINUTE),
                calendar.get(Calendar.SECOND),
            )
        }
    }
}
