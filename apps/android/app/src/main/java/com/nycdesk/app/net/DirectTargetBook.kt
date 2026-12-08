package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import java.util.Locale

/**
 * 直连目标的列表：主控页「直连」分段下拉里能选的那些「被控端地址:端口」。
 *
 * 为什么要有它：直连要手填地址，而同一个地址会被反复连（自己家、公司、客户机房各一台）。
 * 只给两个输入框时，用户每次都得重新念一遍 IP 与端口，念错一位的表现是「连不上」——
 * 与「那台机器没开」在同一句话里，分不出来。
 *
 * 与 [ServerBook] 同一套形状（表 + 选中项、最近使用在前、上限 16、选中项存地址），差别只有两处：
 *   - **没有 pin**：直连身份由 `DirectPinStore` 按地址记，不在这张表里（把两者混在一处，
 *     编辑目标就会把身份一起改了）；
 *   - 地址是 `host:port` 两段拼出来的，IPv6 要带方括号，所以规范化只走 [DirectAddress]。
 *
 * 纯 Kotlin + [Json]，JVM 单测直接跑（落盘键由调用方给）。
 */
object DirectTargetBook {

    /** 上限：与服务器列表同一个理由 —— 挡住写坏的配置把 prefs 撑大。 */
    const val MAX_TARGETS = 16

    /** 落盘版本。旧数据（只有 host/port，或一串地址）照旧可读，见 [decode]。 */
    const val SCHEMA = 1L

    /**
     * 一台被控端。
     *
     * [name] 是可选的：连接成功后自动记一笔时拿不到名称，那时用地址当标题。
     * [lastUsed] 为 0 表示没记过（旧数据迁移、或刚建出来还没连过）。
     */
    data class Entry(
        val host: String,
        val port: Int,
        val name: String? = null,
        val lastUsed: Long = 0L,
    ) {
        /** 显示形态：IPv6 带方括号（与 [DirectAddress.Target.addr] 同一份实现）。 */
        val addr: String get() = DirectAddress.Target(host, port).addr

        /** 认同一个地址的大小写差异：`[FE80::1]` 与 `[fe80::1]` 是同一台。 */
        val key: String get() = addr.lowercase(Locale.US)

        val title: String get() = name?.takeIf { it.isNotBlank() } ?: addr

        fun asTarget(): DirectAddress.Target = DirectAddress.Target(host, port)
    }

    /**
     * 一张表 + 选中项。
     *
     * [selected] 存 `addr` 字符串而不是下标：表会随「最近使用」重排，下标会在一次重排后指向
     * 另一台被控端——用户看到的是「怎么连到别人那台机器上了」。
     */
    data class Book(
        val targets: List<Entry>,
        val selected: String?,
    ) {
        /** 当前选中的目标；选中项已经不在表里（被删、配置坏）时为 null。 */
        fun selectedTarget(): Entry? = targets.firstOrNull { it.addr == selected }

        fun entry(addr: String): Entry? = targets.firstOrNull { it.addr == addr }
    }

    /**
     * 解析磁盘形态。坏条目**逐条跳过**而不是整份丢弃：一条写坏的记录不该让其余目标一起消失。
     *
     * 旧形态三种都认：`{"host":..,"port":..}` 两条字段、`"192.168.1.10:7812"` 一条字符串、
     * 以及根上的 `used` 时间表 —— **旧记录不会被判坏**，它只是缺了新字段。
     *
     * @param migratedAt 迁移时刻（调用方给时钟，纯函数不读系统时间）；只在条目没有任何时间时使用
     */
    fun decode(text: String?, migratedAt: Long = 0L): Book {
        if (text.isNullOrBlank()) return Book(emptyList(), null)
        val root = try {
            Json.parse(text) as? Map<*, *>
        } catch (_: RuntimeException) {
            // 历史文件被手改坏、写到一半断电：历史/列表都是辅助信息，读不出来当空表，
            // 不能让主控页打不开（与服务器列表同一口径，那边由调用方兜底）。
            null
        } ?: return Book(emptyList(), null)
        val raw = root["targets"] as? List<*> ?: return Book(emptyList(), null)
        val legacyTimes = StoredTime.legacyMap(root["used"])
        val entries = ArrayList<Entry>(raw.size)
        for (item in raw) {
            val entry = entryOf(item) ?: continue
            val withTime = entry.copy(
                lastUsed = StoredTime.read((item as? Map<*, *>)?.get("last_used"))
                    ?: legacyTimes[entry.key]
                    ?: legacyTimes[entry.addr]
                    ?: migratedAt,
            )
            if (entries.none { it.key == withTime.key } && entries.size < MAX_TARGETS) entries.add(withTime)
        }
        // 顺序按最近使用：外部写下的文件（手改过、别的端）不必信它的行序。
        // sortedByDescending 是稳定排序，所以「同一时间」的旧数据保持原顺序。
        val ordered = entries.sortedByDescending { it.lastUsed }
        val selected = (root["selected"] as? String)
            ?.let { addr -> ordered.firstOrNull { it.addr == addr || it.key == addr.lowercase(Locale.US) }?.addr }
        return Book(ordered, selected)
    }

    fun encode(book: Book): String = Json.stringify(
        Json.obj(
            "schema" to SCHEMA,
            "selected" to book.selected,
            "targets" to book.targets.map {
                Json.obj(
                    "name" to it.name,
                    "addr" to it.addr,
                    "last_used" to Rfc3339.formatNull(it.lastUsed),
                )
            },
        ),
    )

    /**
     * 加一台并选中它（「添加」、连接成功后自动记一笔都走这里）。
     *
     * 已存在同地址的条目时**合并**而不是覆盖：自动记一笔时没有名称，旧名称必须留着 ——
     * 否则用户起的名字会在下一次连接成功时被悄悄抹掉。
     */
    fun upsert(book: Book, entry: Entry, now: Long = 0L): Book {
        val existing = book.entry(entry.addr)
        val merged = entry.copy(
            name = entry.name?.trim()?.takeIf { it.isNotEmpty() } ?: existing?.name,
            lastUsed = if (now > 0L) now else existing?.lastUsed ?: entry.lastUsed,
        )
        val kept = book.targets.filter { it.key != merged.key }
        val targets = if (kept.size >= MAX_TARGETS) {
            // 满了就丢掉最久没连的那台（表尾）：不加这一条，第 17 台会静默加不进来。
            listOf(merged) + kept.dropLast(1)
        } else {
            listOf(merged) + kept
        }
        return Book(targets, merged.addr)
    }

    /** 选中已存在的一台（不存在则原样返回：界面只该从表里挑）。 */
    fun select(book: Book, addr: String): Book =
        if (book.targets.any { it.addr == addr }) book.copy(selected = addr) else book

    /** 删掉一台；删的是当前选中项时落到表头（= 最近连过的那台）。 */
    fun remove(book: Book, addr: String): Book {
        val targets = book.targets.filter { it.addr != addr }
        val selected = when {
            book.selected != addr -> book.selected
            targets.isEmpty() -> null
            else -> targets.first().addr
        }
        return Book(targets, selected)
    }

    /**
     * 就地编辑一行。地址是表的键，改地址等于换一台：位置、选中项、与旧地址重合的那条记录都跟着走。
     *
     * 与 [upsert] 的差别是「显式清空」：编辑框里的空名称就是用户要清掉它（添加时的空名称表示没有）。
     * 新地址与表里另一台相同时**合并**，否则两条同地址记录会让删除只命中第一条。
     */
    fun edit(book: Book, from: String, next: Entry): Book {
        val current = book.entry(from) ?: return book
        val merged = next.copy(
            name = next.name?.trim()?.takeIf { it.isNotEmpty() },
            lastUsed = if (next.lastUsed > 0L) next.lastUsed else current.lastUsed,
        )
        val targets = book.targets
            .map { if (it.addr == from) merged else it }
            .filter { it.key != merged.key || it === merged }
        val selected = when {
            book.selected == from -> merged.addr
            targets.any { it.addr == book.selected } -> book.selected
            targets.isEmpty() -> null
            else -> targets.first().addr
        }
        return Book(targets, selected)
    }

    /**
     * 添加/编辑对话框里的三个框 → 一条记录；不合格时抛 [DirectAddress.FormatException]。
     *
     * 校验只走 [DirectAddress.combine]：端口 1–65535、host 非空的规则与「连接时」是同一份实现，
     * 让对话框自己写一套就会造出「存得进来、连不出去」的条目。
     */
    fun fromInput(name: String?, hostText: String, portText: String): Entry {
        val target = DirectAddress.combine(hostText, portText)
        return Entry(
            host = target.host,
            port = target.port,
            name = name?.trim()?.takeIf { it.isNotEmpty() },
        )
    }

    /**
     * 一份地址文本 → 一条记录（旧 `direct_pins` 里记着的地址迁移过来时用）。
     * 读不出来的地址抛 [DirectAddress.FormatException]，由调用方跳过那一条。
     */
    fun fromAddress(addr: String, lastUsed: Long = 0L): Entry {
        val target = DirectAddress.parse(addr)
        return Entry(target.host, target.port, lastUsed = lastUsed)
    }

    /** 一条记录里的地址：新形态是 `addr` 字符串，旧形态是 host/port 两条字段。 */
    private fun entryOf(item: Any?): Entry? {
        val map = item as? Map<*, *>
        val text = when {
            map == null -> item as? String
            else -> (map["addr"] as? String) ?: run {
                val host = map["host"] as? String ?: return null
                val port = (map["port"] as? Number)?.toInt() ?: return null
                if (port !in 1..65535) return null
                if (host.contains(':')) "[$host]:$port" else "$host:$port"
            }
        } ?: return null
        return try {
            val target = DirectAddress.parse(text)
            Entry(
                host = target.host,
                port = target.port,
                name = (map?.get("name") as? String)?.trim()?.takeIf { it.isNotEmpty() },
            )
        } catch (_: DirectAddress.FormatException) {
            null
        }
    }

}
