package com.nycdesk.app.net

/**
 * 落盘时间的统一读法（三个列表共用：服务器、直连目标、连接历史）。
 *
 * 为什么要抽出来：三份 JSON 都把时间写成一个 `last_used` / `at` 字段，读的时候都要兼容
 * 上一版的「毫秒数」与旧数据的 `used` 表。三处各抄一遍的后果不只是重复 —— 它们会各自漂移：
 * 某一天一边接受 `0` 表示「没记过」、另一边把它当成 1970，列表顺序就开始「随机」跳动。
 *
 * 纯 Kotlin，零 `android.*`。
 */
internal object StoredTime {

    /**
     * 一个时间字段：新形态是 RFC3339 字符串，旧形态可能是毫秒数。
     * 读不出来、或不是正数，一律当「没记过」（返回 null）。
     */
    fun read(raw: Any?): Long? = when (raw) {
        is String -> try {
            Rfc3339.parse(raw).takeIf { it > 0L }
        } catch (_: IllegalArgumentException) {
            null
        }
        is Number -> raw.toLong().takeIf { it > 0L }
        else -> null
    }

    /**
     * 旧数据的 `used` 表（addr → epoch ms）。键不是字符串、值不是数字的条目逐条跳过：
     * 一条写坏的记录不该让其余地址的时间一起消失。
     */
    fun legacyMap(raw: Any?): Map<String, Long> {
        val map = raw as? Map<*, *> ?: return emptyMap()
        val out = LinkedHashMap<String, Long>()
        for ((addr, ms) in map) {
            val key = addr as? String ?: continue
            val value = (ms as? Number)?.toLong() ?: continue
            out[key] = value
        }
        return out
    }
}
