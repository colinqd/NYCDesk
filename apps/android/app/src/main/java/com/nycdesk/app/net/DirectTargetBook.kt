package com.nycdesk.app.net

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
        override val lastUsed: Long = 0L,
    ) : StoredBookCodec.Row {
        /** 显示形态：IPv6 带方括号（与 [DirectAddress.Target.addr] 同一份实现）。 */
        override val addr: String get() = DirectAddress.Target(host, port).addr

        /** 认同一个地址的大小写差异：`[FE80::1]` 与 `[fe80::1]` 是同一台。 */
        override val key: String get() = addr.lowercase(Locale.US)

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
        fun selectedTarget(): Entry? = selected?.let { StoredBookCodec.entry(targets, it) }

        fun entry(addr: String): Entry? = StoredBookCodec.entry(targets, addr)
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
        val opened = StoredBookCodec.open(text, "targets") ?: return Book(emptyList(), null)
        val entries = ArrayList<Entry>(opened.rows.size)
        for (item in opened.rows) {
            val entry = entryOf(item) ?: continue
            val withTime = entry.copy(
                lastUsed = StoredTime.read((item as? Map<*, *>)?.get("last_used"))
                    ?: opened.legacyTimes[entry.key]
                    ?: opened.legacyTimes[entry.addr]
                    ?: migratedAt,
            )
            if (entries.none { it.key == withTime.key } && entries.size < MAX_TARGETS) entries.add(withTime)
        }
        // 顺序按最近使用：外部写下的文件（手改过、别的端）不必信它的行序。
        // sortedByDescending 是稳定排序，所以「同一时间」的旧数据保持原顺序。
        val ordered = entries.sortedByDescending { it.lastUsed }
        val selected = StoredBookCodec.selectedOf(
            opened.root,
            ordered.flatMap { listOf(it.addr to it.addr, it.key to it.addr) }.toMap(),
            foldCase = true,
        )
        return Book(ordered, selected)
    }

    fun encode(book: Book): String = StoredBookCodec.encode(
        SCHEMA, book.selected, "targets",
        book.targets.map { StoredBookCodec.row(it.addr, it.name, it.lastUsed) },
    )

    /**
     * 加一台并选中它（「添加」、连接成功后自动记一笔都走这里）。
     *
     * 已存在同地址的条目时**合并**而不是覆盖：自动记一笔时没有名称，旧名称必须留着 ——
     * 否则用户起的名字会在下一次连接成功时被悄悄抹掉。
     */
    fun upsert(book: Book, entry: Entry, now: Long = 0L): Book {
        // 自动记一笔时没有名称，旧名称必须留着 —— 否则用户起的名字会在下一次连接成功时被悄悄抹掉。
        val targets = StoredBookCodec.upsert(book.targets, entry, MAX_TARGETS) { next, existing ->
            next.copy(
                name = next.name?.trim()?.takeIf { it.isNotEmpty() } ?: existing?.name,
                lastUsed = if (now > 0L) now else existing?.lastUsed ?: next.lastUsed,
            )
        }
        return Book(targets, targets.first().addr)
    }

    /** 选中已存在的一台（不存在则原样返回：界面只该从表里挑）。 */
    fun select(book: Book, addr: String): Book =
        book.copy(selected = StoredBookCodec.select(book.targets, book.selected, addr))

    /** 删掉一台；删的是当前选中项时落到表头（= 最近连过的那台）。 */
    fun remove(book: Book, addr: String): Book {
        val (targets, selected) = StoredBookCodec.remove(book.targets, book.selected, addr)
        return Book(targets, selected)
    }

    /**
     * 就地编辑一行。地址是表的键，改地址等于换一台：位置、选中项、与旧地址重合的那条记录都跟着走。
     *
     * 与 [upsert] 的差别是「显式清空」：编辑框里的空名称就是用户要清掉它（添加时的空名称表示没有）。
     * 新地址与表里另一台相同时**合并**，否则两条同地址记录会让删除只命中第一条。
     */
    fun edit(book: Book, from: String, next: Entry): Book {
        // 编辑框里的空名称就是用户要清掉它（添加时的空名称表示「没说」）。
        val (targets, selected) = StoredBookCodec.edit(book.targets, book.selected, from, next) { n, current ->
            n.copy(
                name = n.name?.trim()?.takeIf { it.isNotEmpty() },
                lastUsed = if (n.lastUsed > 0L) n.lastUsed else current.lastUsed,
            )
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
