package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 服务器列表（方案 §P0「服务器列表 + 首次引导」）。
 *
 * 关键断言是**多台能共存、选中项不会指错**：表会随「最近使用」重排，如果选中项存的是下标，
 * 一次重排就会指向另一台服务器——用户看到的是「怎么连到别人机器上了」，而不是一条报错。
 *
 * 同一个文件里还有 [ServerListModelTest]：两者共用「表 + 选中项」这套夹具，拆成两个文件
 * 只会把 import 与造表的几行再抄一遍，而 dup 门禁盯的正是这种「新测试从复制开始」。
 */
class ServerBookTest {

    private val own = ConnectCode.Server("127.0.0.1", 9443)
    private val customer = ConnectCode.Server("nyc.example.com", 8443)

    @Test
    fun upsertAddsAndSelects() {
        val book = ServerBook.upsert(ServerBook.Book(emptyList(), null), own)
        assertEquals(1, book.servers.size)
        assertEquals("127.0.0.1:9443", book.selected)
        assertEquals(own, book.selectedServer())
    }

    @Test
    fun upsertMovesRecentlyUsedToFront() {
        var book = ServerBook.upsert(ServerBook.Book(emptyList(), null), own)
        book = ServerBook.upsert(book, customer)
        assertEquals("最近用的排最前", listOf(customer, own), book.servers)
        book = ServerBook.upsert(book, own)
        assertEquals("再用一次就回到表头", listOf(own, customer), book.servers)
        assertEquals("同一台不许重复出现", 2, book.servers.size)
        assertEquals("127.0.0.1:9443", book.selected)
    }

    @Test
    fun selectOnlyExistingEntries() {
        val book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        assertEquals("127.0.0.1:9443", ServerBook.select(book, "127.0.0.1:9443").selected)
        // 不存在的地址不该把选中项改成空指针一样的东西：原样返回，界面照旧显示现在这台。
        assertEquals("nyc.example.com:8443", ServerBook.select(book, "10.9.9.9:1").selected)
    }

    @Test
    fun removeSelectedFallsBackToFirst() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.remove(book, "nyc.example.com:8443")
        assertEquals(1, book.servers.size)
        assertEquals("127.0.0.1:9443", book.selected)
        book = ServerBook.remove(book, "127.0.0.1:9443")
        assertTrue(book.servers.isEmpty())
        assertNull("表空了就不该还指着一台不存在的服务器", book.selected)
        assertNull(book.selectedServer())
    }

    @Test
    fun removeOtherKeepsSelection() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.remove(book, "127.0.0.1:9443")
        assertEquals("nyc.example.com:8443", book.selected)
    }

    @Test
    fun capDropsLeastRecentlyUsed() {
        var book = ServerBook.Book(emptyList(), null)
        repeat(ServerBook.MAX_SERVERS + 1) { i ->
            book = ServerBook.upsert(book, ConnectCode.Server("10.0.0.$i", 9443))
        }
        assertEquals(ServerBook.MAX_SERVERS, book.servers.size)
        assertEquals("10.0.0.${ServerBook.MAX_SERVERS}:9443", book.selected)
        assertTrue(
            "最久没用的那台被挤掉",
            book.servers.none { it.addr == "10.0.0.0:9443" },
        )
    }

    @Test
    fun encodeDecodeKeepsOrderAndSelection() {
        val book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        assertEquals(book, ServerBook.decode(ServerBook.encode(book)))
    }

    @Test
    fun decodeSkipsBadEntriesAndDropsUnknownSelection() {
        val text = """
            {"servers":[
              {"host":"127.0.0.1","port":9443},
              {"host":"bad host","port":1},
              {"host":"x.example","port":70000},
              {"host":"127.0.0.1","port":9443},
              "oops"
            ],"selected":"x.example:70000"}
        """.trimIndent()
        val book = ServerBook.decode(text)
        assertEquals("坏条目逐条跳过、重复项只留一条", 1, book.servers.size)
        assertNull("选中项已经不在表里时必须是 null，而不是一个连不上的幽灵", book.selected)
    }

    @Test
    fun emptyStorageMeansNoServers() {
        assertEquals(0, ServerBook.decode(null).servers.size)
        assertEquals(0, ServerBook.decode("").servers.size)
        assertNull(ServerBook.decode("{\"servers\":[]}").selected)
    }

    @Test
    fun renameMovesAddressInPlaceAndKeepsSelection() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.rename(book, "nyc.example.com:8443", ConnectCode.Server("nyc2.example.com", 9443))
        assertEquals("位置跟着这一行走，不重新排到表头", listOf("nyc2.example.com:9443", own.addr), book.servers.map { it.addr })
        assertEquals("当前项改名之后仍然指向它", "nyc2.example.com:9443", book.selected)
    }

    @Test
    fun renameOntoExistingAddressMergesInsteadOfDuplicating() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.rename(book, customer.addr, own)
        assertEquals("两条同地址的条目会让删除只命中第一条，必须合并", listOf(own), book.servers)
        assertEquals(own.addr, book.selected)
    }

    @Test
    fun usedAtSurvivesRoundTripAndFollowsRenameAndRemove() {
        var book = ServerBook.upsert(ServerBook.Book(emptyList(), null), own, now = 1000L)
        book = ServerBook.upsert(book, customer, now = 2000L)
        assertEquals(2000L, book.usedAt[customer.addr])
        val decoded = ServerBook.decode(ServerBook.encode(book))
        assertEquals("时间要能落盘再读回来", book, decoded)
        val renamed = ServerBook.rename(decoded, customer.addr, ConnectCode.Server("new.example", 8443))
        assertEquals(2000L, renamed.usedAt["new.example:8443"])
        assertNull(renamed.usedAt[customer.addr])
        assertNull(ServerBook.remove(renamed, "new.example:8443").usedAt["new.example:8443"])
    }
}

/**
 * 连接页「服务器」那一块的渲染结论（多台可见、任意一台可删、建议值可一键入库）。
 *
 * 这些断言的共同点是**界面不该再做判断**：哪一行是当前项、删掉当前项之后落到哪台、
 * 建议值在不在表里、表满 16 台时长什么样，全部在这里钉住。Activity 只负责把结论画出来。
 */
class ServerListModelTest {

    private val recent = ConnectCode.Server("100.27.204.28", 8443)
    private val customer = ConnectCode.Server("nyc.example.com", 8443)
    private val office = ConnectCode.Server("10.0.0.5", 9443)
    private val now = 1_700_000_000_000L

    private fun bookOf(vararg servers: ConnectCode.Server, selected: String? = servers.firstOrNull()?.addr) =
        ServerBook.Book(servers.toList(), selected)

    @Test
    fun manyServers_areAllListedInRecencyOrderWithCurrentMarker() {
        val book = bookOf(recent, customer, office, selected = customer.addr)
        val model = ServerListModel.build(book, suggested = null, now = now)
        assertEquals("三台都要出现，而不是只有当前那台", 3, model.items.size)
        assertEquals(listOf(recent.addr, customer.addr, office.addr), model.items.map { it.addr })
        assertEquals("选中项只有一行", listOf(false, true, false), model.items.map { it.isCurrent })
        assertEquals(3, model.count)
        assertEquals(false, model.empty)
        assertTrue("行上要写清几台可展开：${model.header}", model.header.contains("3 台 ▾"))
        assertTrue(model.header.startsWith(customer.addr))
    }

    @Test
    fun deleteOther_keepsCurrentSelection() {
        val book = bookOf(recent, customer, office, selected = recent.addr)
        val after = ServerBook.remove(book, office.addr)
        val model = ServerListModel.build(after, suggested = null, now = now)
        assertEquals(listOf(recent.addr, customer.addr), model.items.map { it.addr })
        assertEquals("删非当前项不该动当前项", recent.addr, model.items.first { it.isCurrent }.addr)
        assertEquals(recent.addr, after.selected)
    }

    @Test
    fun deleteCurrent_fallsBackToNextMostRecent() {
        val book = bookOf(recent, customer, office, selected = recent.addr)
        val after = ServerBook.remove(book, recent.addr)
        assertEquals("删当前项要落到下一台（表头 = 最近使用）", customer.addr, after.selected)
        val model = ServerListModel.build(after, suggested = null, now = now)
        assertEquals(customer.addr, model.items.first { it.isCurrent }.addr)
        assertTrue(model.header.startsWith(customer.addr))
    }

    @Test
    fun emptyBookWithoutSuggestion_offersAnAction() {
        val model = ServerListModel.build(ServerBook.Book(emptyList(), null), suggested = null, now = now)
        assertTrue(model.empty)
        assertTrue(model.items.isEmpty())
        assertEquals(ServerListModel.EMPTY_TEXT, model.header)
        assertTrue("空状态必须是一个能照做的动作", model.header.contains("点这里添加"))
    }

    @Test
    fun suggestionNotSaved_isItsOwnRowWithSaveAction() {
        val model = ServerListModel.build(ServerBook.Book(emptyList(), null), suggested = recent, now = now)
        assertEquals("有建议值就不算空状态", false, model.empty)
        assertEquals(1, model.items.size)
        val row = model.items.single()
        assertTrue(row.canSaveSuggested)
        assertTrue("建议值就是当前生效的那台", row.isCurrent)
        assertEquals("没保存过的东西不能删", false, row.canDelete)
        assertEquals(false, row.canRename)
        assertEquals(0, model.count)
        assertTrue("建议值要标出来，不能冒充已保存的：${model.header}", model.header.contains("（建议）"))
        assertTrue(model.header.contains("点这里保存"))
    }

    @Test
    fun suggestionAlreadySaved_isNotDuplicated() {
        val book = bookOf(recent, customer, selected = customer.addr)
        val model = ServerListModel.build(book, suggested = recent, now = now)
        assertEquals("已在表里的建议值不该再多出一行", 2, model.items.size)
        assertTrue("表里有它就不再是「未保存的建议值」", model.items.none { it.canSaveSuggested })
        assertEquals(2, model.count)
        assertTrue(model.header.startsWith(customer.addr))
        assertEquals(false, model.header.contains("（建议）"))
    }

    @Test
    fun fullBook_listsAllSixteen() {
        var book = ServerBook.Book(emptyList(), null)
        repeat(ServerBook.MAX_SERVERS + 1) { i ->
            book = ServerBook.upsert(book, ConnectCode.Server("10.1.0.$i", 8443), now = now + i)
        }
        val model = ServerListModel.build(book, suggested = null, now = now + 100)
        assertEquals(ServerBook.MAX_SERVERS, model.count)
        assertEquals(ServerBook.MAX_SERVERS, model.items.size)
        assertEquals("10.1.0.${ServerBook.MAX_SERVERS}:8443", model.items.first().addr)
        assertTrue("最久没用的那台被挤掉", model.items.none { it.addr == "10.1.0.0:8443" })
    }

    @Test
    fun subtitle_showsRecencyWhenKnownAndOrderOtherwise() {
        val book = ServerBook.Book(
            listOf(recent, customer),
            recent.addr,
            mapOf(recent.addr to now - 5 * 60_000L),
        )
        val model = ServerListModel.build(book, suggested = null, now = now)
        assertEquals("当前使用 · 5 分钟前", model.items[0].subtitle)
        assertEquals("没有时间戳就退回到次序：最近使用次序 #2", "最近使用次序 #2", model.items[1].subtitle)
    }

    @Test
    fun ago_coversTheBucketsTheUserCanTellApart() {
        assertEquals("刚刚", ServerListModel.ago(now - 1_000L, now))
        assertEquals("刚刚", ServerListModel.ago(now + 5_000L, now))
        assertEquals("3 分钟前", ServerListModel.ago(now - 3 * 60_000L, now))
        assertEquals("2 小时前", ServerListModel.ago(now - 2 * 3_600_000L, now))
        assertEquals("3 天前", ServerListModel.ago(now - 3 * 86_400_000L, now))
        assertEquals("很久以前", ServerListModel.ago(now - 60L * 86_400_000L, now))
        assertNull("空表没有行，也就没有副标题", ServerListModel.build(
            ServerBook.Book(emptyList(), null), null, now,
        ).items.firstOrNull())
    }
}
