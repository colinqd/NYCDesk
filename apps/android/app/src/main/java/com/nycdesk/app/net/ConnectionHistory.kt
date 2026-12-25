package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json

/**
 * 主控端的连接历史（NYCD-186）：设置页三张角色卡删掉之后，「连过哪几台、结果如何」留在主控页。
 *
 * 只记四样东西：目标 / 方式 / 时间 / 结果。
 *   - **不记配对码**：它是唯一进门凭证，抄进一份「历史」就等于给自己造了第二个副本；
 *   - **不记 pin**：身份材料只该留在专门的位置（服务器列表那一条、`DirectPinStore` 那一条）；
 *   - **不记失败原文**：异常文本里可能夹着地址甚至身份指纹，而历史只是给用户认路的。
 *
 * 上限 50 条、按时间倒序、坏文件当空表：历史是辅助信息，读不出来不该让主控页打不开。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑（落盘键由调用方给）。
 */
object ConnectionHistory {

    /** 50 条够认「最近连过谁」，再多只是把 prefs 撑大。 */
    const val MAX_ENTRIES = 50

    const val SCHEMA = 1L

    /** 连接方式。与 [ConnectScreen.Mode][com.nycdesk.app.view.ConnectScreen.Mode] 同一组两种，但这里是**数据**，不带界面包依赖。 */
    enum class Mode(val label: String) {
        DIRECT("直连"),
        SIGNALING("信令服务器"),
    }

    enum class Result(val label: String) {
        SUCCESS("成功"),
        FAILED("失败"),
    }

    /** 一条记录。[target] 直连是被控端 `host:port`，信令是那台信令服务器 `host:port`。 */
    data class Entry(
        val target: String,
        val mode: Mode,
        val at: Long,
        val result: Result,
    )

    /**
     * 追加一条并保持「最新在前、最多 50 条」。
     *
     * [target] 会先剥掉可能粘进来的配对码（`码@主机:端口`）：连接串那条路径上的码不该因为
     * 有人在这里漏了一手就落盘。空目标不记（没有地址的历史行给不出任何信息）。
     */
    fun record(entries: List<Entry>, target: String, mode: Mode, result: Result, at: Long): List<Entry> {
        val clean = cleanTarget(target)
        if (clean.isEmpty()) return entries
        return add(entries, Entry(clean, mode, at, result))
    }

    fun add(entries: List<Entry>, entry: Entry): List<Entry> =
        (listOf(entry) + entries).take(MAX_ENTRIES)

    fun encode(entries: List<Entry>): String = Json.stringify(
        Json.obj(
            "schema" to SCHEMA,
            "entries" to entries.map {
                Json.obj(
                    "target" to it.target,
                    "mode" to it.mode.name.lowercase(),
                    "result" to it.result.name.lowercase(),
                    "at" to Rfc3339.formatNull(it.at),
                )
            },
        ),
    )

    /**
     * 解析磁盘形态：坏条目逐条跳过、按时间倒序、最多 [MAX_ENTRIES] 条。
     * 整份 JSON 坏掉（手改坏、写一半断电）就当空表。
     */
    fun decode(text: String?): List<Entry> {
        if (text.isNullOrBlank()) return emptyList()
        val root = try {
            Json.parse(text) as? Map<*, *>
        } catch (_: RuntimeException) {
            null
        } ?: return emptyList()
        val raw = root["entries"] as? List<*> ?: return emptyList()
        val out = ArrayList<Entry>(raw.size)
        for (item in raw) {
            val map = item as? Map<*, *> ?: continue
            val target = cleanTarget(map["target"] as? String ?: continue)
            if (target.isEmpty()) continue
            val mode = (map["mode"] as? String)?.let { value ->
                Mode.entries.firstOrNull { it.name.equals(value, ignoreCase = true) }
            } ?: continue
            val result = (map["result"] as? String)?.let { value ->
                Result.entries.firstOrNull { it.name.equals(value, ignoreCase = true) }
            } ?: continue
            val at = StoredTime.read(map["at"]) ?: continue
            out.add(Entry(target, mode, at, result))
        }
        return out.sortedByDescending { it.at }.take(MAX_ENTRIES)
    }

    /**
     * 一条连接串/地址 → 只留地址。`ABCD-1234@192.168.1.10:7812` 取 `@` 之后那一段；
     * 多次出现 `@` 也只取最后一段（前面那些都是被试过的码）。
     */
    fun cleanTarget(raw: String?): String {
        val text = raw?.trim().orEmpty()
        if (text.isEmpty()) return ""
        val at = text.lastIndexOf('@')
        return (if (at >= 0) text.substring(at + 1) else text).trim()
    }

}

/**
 * 历史区块的渲染结论：哪些行、什么顺序、空态写什么、清空按钮在不在。
 *
 * 被控端那一页也用这一份：入站历史这一版还没有落盘记录，所以它给的是「空 + 没有清空按钮」——
 * 没有数据可清就不该有个假按钮，那会让用户以为清掉了什么。
 */
object ConnectionHistoryModel {

    const val EMPTY_TEXT = "还没有连接记录 —— 连一次之后会出现在这里"

    /** 被控端未实现时的空态：说清为什么没有记录，而不是显示一个空盒子。 */
    const val INBOUND_UNSUPPORTED_TEXT = "本端暂不支持被控，暂无入站记录"

    const val CLEAR_TEXT = "清空"

    /** 一行：目标 + 「方式 · 多久以前 · 结果」。[failed] 只用来给界面选颜色。 */
    data class Row(
        val target: String,
        val mode: String,
        val result: String,
        val at: Long,
        val subtitle: String,
        val failed: Boolean,
    )

    data class Model(
        val rows: List<Row>,
        val hint: String,
        val emptyText: String,
        val empty: Boolean,
        /** 没有数据可清时按钮不出现：假按钮比没有按钮更糟。 */
        val clearEnabled: Boolean,
    )

    /** 主控页：自己连出去的那份历史（直连与信令混在一张表里，靠「方式」分清）。 */
    fun outbound(entries: List<ConnectionHistory.Entry>, now: Long): Model {
        val rows = entries.sortedByDescending { it.at }.map { row(it, now) }
        return Model(
            rows = rows,
            hint = if (rows.isEmpty()) "" else "最多 ${ConnectionHistory.MAX_ENTRIES} 条 · 只记目标、方式与结果",
            emptyText = EMPTY_TEXT,
            empty = rows.isEmpty(),
            clearEnabled = rows.isNotEmpty(),
        )
    }

    /**
     * 被控端页：入站连接历史。
     *
     * [supported] 是「本端能不能被控」这一层能力（调用方传 true；false 分支保留给不支持被控的端）。
     * 不支持时给的是一句解释 + **没有**清空按钮；等能力落地，同一个入口直接开始显示记录。
     */
    fun inbound(entries: List<ConnectionHistory.Entry>, now: Long, supported: Boolean): Model {
        if (!supported) {
            return Model(
                rows = emptyList(),
                hint = "",
                emptyText = INBOUND_UNSUPPORTED_TEXT,
                empty = true,
                clearEnabled = false,
            )
        }
        val rows = entries.sortedByDescending { it.at }.map { row(it, now) }
        return Model(
            rows = rows,
            hint = if (rows.isEmpty()) "" else "最多 ${ConnectionHistory.MAX_ENTRIES} 条",
            emptyText = "还没有人连进来过",
            empty = rows.isEmpty(),
            clearEnabled = rows.isNotEmpty(),
        )
    }

    private fun row(entry: ConnectionHistory.Entry, now: Long): Row = Row(
        target = entry.target,
        mode = entry.mode.label,
        result = entry.result.label,
        at = entry.at,
        subtitle = "${entry.mode.label} · ${ServerListModel.ago(entry.at, now)} · ${entry.result.label}",
        failed = entry.result == ConnectionHistory.Result.FAILED,
    )
}
