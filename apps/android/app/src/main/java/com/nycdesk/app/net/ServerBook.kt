package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json

/**
 * 服务器列表（用户自己的、客户的各一台，甚至更多）。
 *
 * 为什么需要它：方案约束里第一条就是**不内置唯一服务器**（客户要能自建）。只给一个输入框时，
 * 「当前用哪台」必须有个地方记着，否则用户每次都得把 `主机:端口` 再抄一遍——那等于把
 * 「一个连接串」变成了「一个很长的连接串」。
 *
 * 存的就是一张表 + 一个选中项：
 *   - 表里可以有 0..[MAX_SERVERS] 台，增删都可；
 *   - 每台还有 **名称**（可空，空则显示地址）、**服务端 pin**（64 位 hex，可空）与上次使用时间；
 *   - 选中项存 `addr` 字符串（表会按最近使用重排，存下标会在一次重排后指向另一台）；
 *   - **没有 pin 的条目可以保存，但不能被选中使用**（判据在 [ServerListModel]，本文件只负责存）。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑（落盘键由调用方给）。
 */
object ServerBook {

    /** 上限：多到没有意义（没有人有 16 台信令服务器），够挡住写坏的配置把 prefs 撑大。 */
    const val MAX_SERVERS = 16

    /** 落盘版本。旧版本没有这一项（`servers` 里只有 host/port），读到它就是「旧数据」。 */
    const val SCHEMA = 1L

    /**
     * 一台服务器。
     *
     * [pin] 是**这台服务器的身份**（服务端证书的 SPKI SHA-256），不是全局设置：换服务器必然换
     * pin，而把两者分开存就会造出「只改了地址、pin 还是旧的」这个中间态——它的表现是
     * `TLS_PIN_MISMATCH`，用户看到的却是"你填错了 pin"。
     */
    data class Entry(
        val host: String,
        val port: Int,
        val name: String? = null,
        val pin: String? = null,
        /** 上次使用时间（epoch ms）；0 = 没记过（旧数据迁移、或刚建出来还没连过）。 */
        val lastUsed: Long = 0L,
    ) {
        val addr: String get() = "$host:$port"

        /** 列表主标题：名称优先，没名称就显示地址（没有名字的东西也得能认出来）。 */
        val title: String get() = name?.takeIf { it.isNotBlank() } ?: addr

        val pinned: Boolean get() = pin != null

        fun asServer(): ConnectCode.Server = ConnectCode.Server(host, port)
    }

    /**
     * 一本书：服务器表 + 选中项。
     *
     * [selected] 存的是 `host:port` 字符串而不是下标：表会重排（最近使用前移），下标会在
     * 一次重排之后指向另一台服务器——那种错法用户完全看不出来，只会觉得「怎么连到别人机器上」。
     */
    data class Book(
        val servers: List<Entry>,
        val selected: String?,
    ) {
        /** 当前选中的服务器；选中项已经不在表里（被删、配置坏）时为 null。 */
        fun selectedServer(): Entry? = servers.firstOrNull { it.addr == selected }

        fun entry(addr: String): Entry? = servers.firstOrNull { it.addr == addr }
    }

    /**
     * 解析磁盘形态。坏条目**逐条跳过**而不是整份丢弃：一条写坏的记录不该让其余服务器一起消失，
     * 否则用户会看到「我两台服务器都没了」，而他什么都没做。
     *
     * 旧数据（只有 host/port，时间在根上的 `used` 表里）照旧可读：名称与 pin 为空、时间用
     * [migratedAt] 补上——**旧记录不会被判坏**，它只是缺了新字段。
     *
     * @param migratedAt 迁移时刻（调用方给时钟，纯函数不读系统时间）；只在条目没有任何时间时使用
     */
    fun decode(text: String?, migratedAt: Long = 0L): Book {
        if (text.isNullOrBlank()) return Book(emptyList(), null)
        val root = Json.parse(text) as? Map<*, *> ?: return Book(emptyList(), null)
        val raw = root["servers"] as? List<*> ?: return Book(emptyList(), null)
        val legacyTimes = legacyTimes(root["used"])
        val entries = ArrayList<Entry>(raw.size)
        for (item in raw) {
            val map = item as? Map<*, *> ?: continue
            val server = serverOf(map) ?: continue
            val addr = server.addr
            val entry = Entry(
                host = server.host,
                port = server.port,
                name = (map["name"] as? String)?.trim()?.takeIf { it.isNotEmpty() },
                pin = readPin(map["pin"]),
                lastUsed = readTime(map["last_used"]) ?: legacyTimes[addr] ?: migratedAt,
            )
            if (entries.none { it.addr == addr } && entries.size < MAX_SERVERS) entries.add(entry)
        }
        // 顺序按最近使用：外部写下的文件（别的端、手改过）不必信它的行序。
        // sortedBy 是稳定排序，所以「同一时间」的旧数据保持原顺序。
        val ordered = entries.sortedByDescending { it.lastUsed }
        val selected = (root["selected"] as? String)?.takeIf { addr -> ordered.any { it.addr == addr } }
        return Book(ordered, selected)
    }

    fun encode(book: Book): String = Json.stringify(
        Json.obj(
            "schema" to SCHEMA,
            "selected" to book.selected,
            "servers" to book.servers.map {
                Json.obj(
                    "name" to it.name,
                    "addr" to it.addr,
                    "pin" to it.pin,
                    "last_used" to Rfc3339.formatNull(it.lastUsed),
                )
            },
        ),
    )

    /**
     * 加一台并选中它（`保存这台`、粘贴连接串、以及添加对话框都走这里）。
     *
     * 已存在同地址的条目时**合并**而不是覆盖：新给的 [Entry.name] / [Entry.pin] 为空表示
     * 「这次没说」，旧值必须留着——否则「只输配对码、串里带地址」那种连接会把用户配好的
     * pin 悄悄抹掉，下一次就变成「缺 pin，不能使用」。
     *
     * 最近使用的排最前：[now] 是调用方给的时间（0 = 不记）。
     */
    fun upsert(book: Book, entry: Entry, now: Long = 0L): Book {
        val existing = book.entry(entry.addr)
        val merged = entry.copy(
            name = entry.name ?: existing?.name,
            pin = entry.pin ?: existing?.pin,
            lastUsed = when {
                now > 0L -> now
                else -> existing?.lastUsed ?: entry.lastUsed
            },
        )
        val kept = book.servers.filter { it.addr != entry.addr }
        val servers = if (kept.size >= MAX_SERVERS) {
            // 满了就丢掉最久没用的那台（表尾）：不加这一条，第 17 台会静默加不进来。
            listOf(merged) + kept.dropLast(1)
        } else {
            listOf(merged) + kept
        }
        return Book(servers, merged.addr)
    }

    /** 选中已存在的一台（不存在则原样返回：界面只该从表里挑）。 */
    fun select(book: Book, addr: String): Book =
        if (book.servers.any { it.addr == addr }) book.copy(selected = addr) else book

    /** 删掉一台；删的是当前选中项时选中项落到表头（或空表则无选中）。 */
    fun remove(book: Book, addr: String): Book {
        val servers = book.servers.filter { it.addr != addr }
        val selected = when {
            book.selected != addr -> book.selected
            servers.isEmpty() -> null
            else -> servers.first().addr
        }
        return Book(servers, selected)
    }

    /**
     * 就地编辑一行（地址、名称、pin 都能改）。地址是表的键，改地址等于换一台：位置、选中项、
     * 与旧地址重合的那条记录都跟着这一行走。
     *
     * 与 [upsert] 的差别是**位置**与「显式清空」：编辑对话框里的空名称/空 pin 就是用户要清掉它；
     * 添加走 upsert，那里的空值表示「没说」。
     *
     * 新地址与表里另一台相同时**合并**而不是留下两条同地址记录：两条同 addr 的条目会让
     * 删除/选中都只命中第一条，另一条永远删不掉。
     */
    fun edit(book: Book, from: String, next: Entry): Book {
        val current = book.entry(from) ?: return book
        val merged = next.copy(
            name = next.name?.trim()?.takeIf { it.isNotEmpty() },
            pin = next.pin,
            lastUsed = if (next.lastUsed > 0L) next.lastUsed else current.lastUsed,
        )
        val servers = book.servers
            .map { if (it.addr == from) merged else it }
            .filter { it.addr != merged.addr || it === merged }
        val selected = when {
            book.selected == from -> merged.addr
            servers.any { it.addr == book.selected } -> book.selected
            servers.isEmpty() -> null
            else -> servers.first().addr
        }
        return Book(servers, selected)
    }

    /** 连接成功（或 TOFU 验过）之后把身份写回这一条：列表里的 pin 必须是**真的验过**的那个值。 */
    fun withPin(book: Book, addr: String, pin: String): Book {
        val entry = book.entry(addr) ?: return book
        return book.copy(
            servers = book.servers.map { if (it.addr == addr) entry.copy(pin = pin) else it },
        )
    }

    /** 旧数据（`used` 表：addr → epoch ms）里的时间。 */
    private fun legacyTimes(raw: Any?): Map<String, Long> {
        val map = raw as? Map<*, *> ?: return emptyMap()
        val out = LinkedHashMap<String, Long>()
        for ((addr, ms) in map) {
            val key = addr as? String ?: continue
            val value = (ms as? Number)?.toLong() ?: continue
            out[key] = value
        }
        return out
    }

    /** 一条记录里的地址：新形态是 `addr` 字符串，旧形态是 host/port 两个字段。 */
    private fun serverOf(map: Map<*, *>): ConnectCode.Server? {
        val text = (map["addr"] as? String)
            ?: run {
                val host = map["host"] as? String ?: return null
                val port = (map["port"] as? Number)?.toInt() ?: return null
                "$host:$port"
            }
        return try {
            ConnectCode.parseServerText(text)
        } catch (_: ConnectCode.FormatException) {
            null
        }
    }

    private fun readPin(raw: Any?): String? = PinHex.normalizeOrNull(raw as? String)

    private fun readTime(raw: Any?): Long? = when (raw) {
        is String -> try {
            Rfc3339.parse(raw).takeIf { it > 0L }
        } catch (_: IllegalArgumentException) {
            null
        }
        // 兼容上一版可能写进来的数字时间：读得出来就用，读不出来当没记过。
        is Number -> raw.toLong().takeIf { it > 0L }
        else -> null
    }
}
