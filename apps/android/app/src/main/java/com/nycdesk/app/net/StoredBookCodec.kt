package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import java.util.Locale

/**
 * 「表 + 选中项」的落盘骨架：[ServerBook] 与 [DirectTargetBook] 的行字段不同
 * （服务器有 pin、地址是 `host:port`；直连目标的地址要过 [DirectAddress]），
 * 但根结构、去重、最近使用排序、选中项规则、增删改的语义是同一件事。
 *
 * 为什么抽出来：两份各写一遍时，改口径只改一处就会造出「一边存得进、另一边读不出」
 * 或者「选中项指向刚删掉的那台」——后者是本文件里 [selectedOf] 存在的唯一理由。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑。
 */
internal object StoredBookCodec {

    /**
     * 一条可落盘的记录。
     *
     * [key] 是「同一台」的归一化身份：直连目标按小写地址去重，服务器就是 `host:port` 本身。
     * [lastUsed] 为 0 表示没记过（旧数据迁移、或刚建出来还没连过）。
     */
    interface Row {
        val addr: String
        val key: String
        val lastUsed: Long
    }

    /** 解析出来的根 + 表 + 旧数据的时间表（旧形态把时间记在根上的 `used` 里）。 */
    class Opened(val root: Map<*, *>, val rows: List<*>, val legacyTimes: Map<String, Long>)

    /**
     * 解析落盘文本的根。坏文件（手改坏、写到一半断电）当空表：历史/列表是辅助信息，
     * 读不出来不能让主控页打不开。
     */
    fun open(text: String?, listKey: String): Opened? {
        if (text.isNullOrBlank()) return null
        val root = try {
            Json.parse(text) as? Map<*, *>
        } catch (_: RuntimeException) {
            null
        } ?: return null
        val rows = root[listKey] as? List<*> ?: return null
        return Opened(root, rows, StoredTime.legacyMap(root["used"]))
    }

    /**
     * 选中项：只认表里真实存在的地址，返回**记录里的** `addr` 形态。
     *
     * [addrs] 把每种可接受写法映射到规范的 `addr`；[foldCase] 打开时才额外接受小写形态
     * （直连目标的 IPv6 地址对大小写不敏感，服务器的 `host:port` 则按原样比）。
     * 表里没有的值一律当没选中 —— 外部写坏的文件不许让页面「选中一台不存在的机器」。
     */
    fun selectedOf(root: Map<*, *>, addrs: Map<String, String>, foldCase: Boolean = false): String? =
        (root["selected"] as? String)?.let { wanted ->
            addrs[wanted] ?: if (foldCase) addrs[wanted.lowercase(Locale.US)] else null
        }

    /** 落盘外形：`{schema, selected, <listKey>: [...]}`。字段顺序就是落盘字节顺序。 */
    fun encode(schema: Long, selected: String?, listKey: String,
               rows: List<Map<String, Any?>>): String =
        Json.stringify(Json.obj("schema" to schema, "selected" to selected, listKey to rows))

    /** 一行（无身份字段：直连目标的身份由 `DirectPinStore` 按地址另存）。 */
    fun row(addr: String, name: String?, lastUsed: Long): Map<String, Any?> =
        Json.obj("name" to name, "addr" to addr, "last_used" to Rfc3339.formatNull(lastUsed))

    /** 一行（带服务端 pin：列表里的 pin 必须是**真的验过**的那个值）。 */
    fun rowWithPin(addr: String, name: String?, pin: String?, lastUsed: Long): Map<String, Any?> =
        Json.obj(
            "name" to name,
            "addr" to addr,
            "pin" to pin,
            "last_used" to Rfc3339.formatNull(lastUsed),
        )

    /** 按地址找一条；只用来读，不改变顺序。 */
    fun <T : Row> entry(rows: List<T>, addr: String): T? = rows.firstOrNull { it.addr == addr }

    /**
     * 加一条并把它排到表头。已存在同 key 的条目时**合并**而不是覆盖：[merge] 由各簿给，
     * 因为「这次没说」的字段在该簿里含义不同（服务器 pin、直连目标名称）。
     *
     * 满了就丢掉最久没连的那台（表尾）：不加这一条，第 N+1 台会静默加不进来。
     */
    fun <T : Row> upsert(rows: List<T>, entry: T, max: Int, merge: (T, T?) -> T): List<T> {
        val merged = merge(entry, rows.firstOrNull { it.addr == entry.addr })
        val kept = rows.filter { it.key != merged.key }
        return if (kept.size >= max) listOf(merged) + kept.dropLast(1) else listOf(merged) + kept
    }

    /** 选中已存在的一台（不存在则原样返回：界面只该从表里挑）。 */
    fun <T : Row> select(rows: List<T>, selected: String?, addr: String): String? =
        if (rows.any { it.addr == addr }) addr else selected

    /** 删掉一台；删的是当前选中项时选中项落到表头（或空表则无选中）。 */
    fun <T : Row> remove(rows: List<T>, selected: String?, addr: String): Pair<List<T>, String?> {
        val kept = rows.filter { it.addr != addr }
        val next = when {
            selected != addr -> selected
            kept.isEmpty() -> null
            else -> kept.first().addr
        }
        return kept to next
    }

    /**
     * 就地编辑一行。地址是表的键，改地址等于换一台：位置、选中项都跟着这一行走；
     * 新地址与表里另一台重合时**合并**（否则两条同 key 记录会让删除只命中第一条）。
     */
    fun <T : Row> edit(rows: List<T>, selected: String?, from: String, next: T,
                       merge: (T, T) -> T): Pair<List<T>, String?> {
        val current = rows.firstOrNull { it.addr == from } ?: return rows to selected
        val merged = merge(next, current)
        val kept = rows
            .map { if (it.addr == from) merged else it }
            .filter { it.key != merged.key || it === merged }
        val nextSelected = when {
            selected == from -> merged.addr
            kept.any { it.addr == selected } -> selected
            kept.isEmpty() -> null
            else -> kept.first().addr
        }
        return kept to nextSelected
    }
}

/**
 * 解析 + 逐条跳过坏记录 + 按 key 去重 + 截到上限 + 按最近使用排序。
 *
 * 两条簿的这段循环逐行相同，只有 `parse` 与上限不同；各写一遍就是「改一处漏一处」
 * （含排序：`sortedByDescending` 是稳定排序，同一时间的旧数据保持原序，这条约定也只留一处）。
 */
internal fun <T : StoredBookCodec.Row> StoredBookCodec.Opened.decodeRows(
    max: Int,
    parse: (Any?) -> T?,
): List<T> {
    val entries = ArrayList<T>(rows.size)
    for (item in rows) {
        val entry = parse(item) ?: continue
        if (entries.none { it.key == entry.key } && entries.size < max) entries.add(entry)
    }
    return entries.sortedByDescending { it.lastUsed }
}
