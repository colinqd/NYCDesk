package com.nycdesk.app.net

import java.text.SimpleDateFormat
import java.util.Locale
import java.util.TimeZone

/**
 * 落盘时间：`2026-12-08T05:20:00Z`。
 *
 * 为什么服务器列表不存 epoch 毫秒：同一份 `signaling-servers.json` 三端都要读，
 * 而三端各自写下的毫秒数没有任何一眼能懂的含义；RFC3339 至少在文本里就是那句话。
 *
 * 只认「秒」粒度：分钟以内的时间差对用户没有用处（列表按最近使用排序，不显示秒）。
 */
object Rfc3339 {

    private val UTC: TimeZone = TimeZone.getTimeZone("UTC")

    /** 解析 `Z` 结尾或带 `+08:00` 偏移的写法（三端都接受偏移，拒绝其中一种只会造出端间不一致）。 */
    fun parse(text: String): Long {
        for (pattern in arrayOf("yyyy-MM-dd'T'HH:mm:ssXXX", "yyyy-MM-dd'T'HH:mm:ss'Z'")) {
            val format = SimpleDateFormat(pattern, Locale.US).apply {
                timeZone = UTC
                isLenient = false
            }
            try {
                format.parse(text)?.let { return it.time }
            } catch (_: Exception) {
                // 换下一个格式
            }
        }
        throw IllegalArgumentException("不是 RFC3339 时间：$text")
    }

    /** `0` 表示「没记过」，落盘写 null —— 一个 1970 年的时间戳比「没有」更容易被误读。 */
    fun formatNull(ms: Long?): String? = ms?.takeIf { it > 0L }?.let { format(it) }

    fun format(ms: Long): String =
        SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.US)
            .apply { timeZone = UTC }
            .format(java.util.Date(ms))
}
