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
    data class Book(val servers: List<ConnectCode.Server>, val selected: String?) {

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
        return Book(servers, selected)
    }

    fun encode(book: Book): String = Json.stringify(
        Json.obj(
            "servers" to book.servers.map { Json.obj("host" to it.host, "port" to it.port) },
            "selected" to book.selected,
        ),
    )

    /**
     * 加一台并选中它。已经存在就只选中（不重复、不重置顺序以外的任何东西）。
     *
     * 最近使用的排最前：这里没有时间戳，靠「表头 = 上次用的」表达，少一份会走样的状态。
     */
    fun upsert(book: Book, server: ConnectCode.Server): Book {
        if (book.servers.none { it.addr == server.addr } && book.servers.size >= MAX_SERVERS) {
            // 满了就丢掉最久没用的那台（表尾）：不加这一条，第 17 台会静默加不进来。
            val kept = book.servers.take(MAX_SERVERS - 1)
            return Book(listOf(server) + kept, server.addr)
        }
        return Book(listOf(server) + book.servers.filter { it.addr != server.addr }, server.addr)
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
}
