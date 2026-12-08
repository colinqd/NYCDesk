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
 *   - 选中项记住上次用的那台（换设备/重装都不该让人重新找）；
 *   - **顺序按最近使用**：列表对话框里最上面那台就是上次连的，不用再认。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑（落盘键由调用方给）。
 */
object ServerBook {

    /** 上限：多到没有意义（没有人有 16 台信令服务器），够挡住写坏的配置把 prefs 撑大。 */
    const val MAX_SERVERS = 16

    /**
     * 一本书：服务器表 + 选中项。
     *
     * [selected] 存的是 `host:port` 字符串而不是下标：表会重排（最近使用前移），下标会在
     * 一次重排之后指向另一台服务器——那种错法用户完全看不出来，只会觉得「怎么连到别人机器上」。
     */
    data class Book(
        val servers: List<ConnectCode.Server>,
        val selected: String?,
        /**
         * 每台的最近使用时间（epoch ms），键是 `host:port`。
         *
         * 顺序已经表达了「最近用的在前」，但只说得出「比另一台近」，说不出「三天前」——
         * 用户看到一台不认识的地址时，时间才是判断「这是我上次用的那台吗」的依据。
         * 缺省为空：旧版本写下的书没有这一项，读出来照旧可用。
         */
        val usedAt: Map<String, Long> = emptyMap(),
    ) {

        /** 当前选中的服务器；选中项已经不在表里（被删、配置坏）时为 null。 */
        fun selectedServer(): ConnectCode.Server? = servers.firstOrNull { it.addr == selected }
    }

    /**
     * 解析磁盘形态。坏条目**逐条跳过**而不是整份丢弃：一条写坏的记录不该让其余服务器一起消失，
     * 否则用户会看到「我两台服务器都没了」，而他什么都没做。
     */
    fun decode(text: String?): Book {
        if (text.isNullOrBlank()) return Book(emptyList(), null)
        val root = Json.parse(text) as? Map<*, *> ?: return Book(emptyList(), null)
        val raw = root["servers"] as? List<*> ?: return Book(emptyList(), null)
        val servers = ArrayList<ConnectCode.Server>(raw.size)
        for (item in raw) {
            val map = item as? Map<*, *> ?: continue
            val host = map["host"] as? String ?: continue
            val port = (map["port"] as? Number)?.toInt() ?: continue
            val server = try {
                EndpointConfig.validate(EndpointConfig.Endpoint(host, port))
            } catch (_: EndpointConfig.ConfigException) {
                continue
            }
            val validated = ConnectCode.Server(server.host, server.port)
            if (servers.none { it.addr == validated.addr } && servers.size < MAX_SERVERS) {
                servers.add(validated)
            }
        }
        val selected = (root["selected"] as? String)?.takeIf { addr -> servers.any { it.addr == addr } }
        // 时间是可选的：读不出来就当「没记过」，条目的存在与选中项都不受影响。
        val usedAt = LinkedHashMap<String, Long>()
        val rawUsed = root["used"] as? Map<*, *>
        if (rawUsed != null) {
            for ((addr, ms) in rawUsed) {
                val key = addr as? String ?: continue
                val value = (ms as? Number)?.toLong() ?: continue
                if (servers.any { it.addr == key }) usedAt[key] = value
            }
        }
        return Book(servers, selected, usedAt)
    }

    fun encode(book: Book): String = Json.stringify(
        Json.obj(
            "servers" to book.servers.map { Json.obj("host" to it.host, "port" to it.port) },
            "selected" to book.selected,
            // 只写表里还存在的条目：删掉的服务器不该在时间表里留一条谁也看不见的记录。
            "used" to book.usedAt.filterKeys { addr -> book.servers.any { it.addr == addr } },
        ),
    )

    /**
     * 加一台并选中它。已经存在就只选中（不重复、不重置顺序以外的任何东西）。
     *
     * 最近使用的排最前：这里没有时间戳，靠「表头 = 上次用的」表达，少一份会走样的状态。
     * [now] 是调用方给的时间（0 = 不记）：纯函数不读系统时钟，测试才能钉住文案。
     */
    fun upsert(book: Book, server: ConnectCode.Server, now: Long = 0L): Book {
        val kept = book.servers.filter { it.addr != server.addr }
        val usedAt = if (now > 0L) book.usedAt + (server.addr to now) else book.usedAt
        if (kept.size >= MAX_SERVERS) {
            // 满了就丢掉最久没用的那台（表尾）：不加这一条，第 17 台会静默加不进来。
            val dropped = kept.last()
            return Book(listOf(server) + kept.dropLast(1), server.addr, usedAt - dropped.addr)
        }
        return Book(listOf(server) + kept, server.addr, usedAt)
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
        return Book(servers, selected, book.usedAt - addr)
    }

    /**
     * 改名（编辑 `host:port`）。地址是表的键，改名等于换一台：位置、选中项、最近使用时间都跟着走。
     *
     * 新地址与表里另一台相同时**合并**而不是留下两条同地址记录：两条同 addr 的条目会让
     * 删除/选中都只命中第一条，另一条永远删不掉。
     */
    fun rename(book: Book, from: String, to: ConnectCode.Server): Book {
        if (from == to.addr) return book
        if (book.servers.none { it.addr == from }) return book
        val servers = book.servers
            .map { if (it.addr == from) to else it }
            .distinctBy { it.addr }
        val selected = when {
            book.selected == from -> to.addr
            servers.any { it.addr == book.selected } -> book.selected
            servers.isEmpty() -> null
            else -> servers.first().addr
        }
        val usedAt = LinkedHashMap<String, Long>()
        for ((addr, ms) in book.usedAt) {
            val key = if (addr == from) to.addr else addr
            if (servers.any { it.addr == key } && key !in usedAt) usedAt[key] = ms
        }
        return Book(servers, selected, usedAt)
    }
}
