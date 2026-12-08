package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 服务器列表（方案 §P0「服务器列表 + 首次引导」；NYCD-183 起每台还带名称与服务端 pin）。
 *
 * 关键断言是**多台能共存、选中项不会指错**：表会随「最近使用」重排，如果选中项存的是下标，
 * 一次重排就会指向另一台服务器——用户看到的是「怎么连到别人机器上了」，而不是一条报错。
 *
 * 同一个文件里还有 [ServerListModelTest]：两者共用「表 + 选中项」这套夹具，拆成两个文件
 * 只会把 import 与造表的几行再抄一遍，而 dup 门禁盯的正是这种「新测试从复制开始」。
 */
class ServerBookTest {

    private val pin = "a5".repeat(32)
    private val own = entry("127.0.0.1", 9443)
    private val customer = entry("nyc.example.com", 8443)

    private fun entry(host: String, port: Int, name: String? = null, pin: String? = this.pin) =
        ServerBook.Entry(host, port, name, pin)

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
    fun upsertWithoutNameOrPinKeepsTheExistingOnes() {
        val named = entry("127.0.0.1", 9443, name = "生产", pin = pin)
        val book = ServerBook.upsert(ServerBook.Book(emptyList(), null), named)
        // 粘贴「码@主机:端口」走的正是这条路：串里没有名称与 pin，不能把用户配好的值抹掉。
        val after = ServerBook.upsert(book, entry("127.0.0.1", 9443, pin = null), now = 42L)
        assertEquals("生产", after.selectedServer()!!.name)
        assertEquals(pin, after.selectedServer()!!.pin)
        assertEquals(42L, after.selectedServer()!!.lastUsed)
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
    fun threeDifferentAddressesStayThreeInRecencyOrder() {
        var book = ServerBook.Book(emptyList(), null)
        for (i in 1..3) book = ServerBook.upsert(book, entry("10.0.0.$i", 8443), now = i.toLong())
        assertEquals("添加是追加，不是覆盖", 3, book.servers.size)
        assertEquals(
            listOf("10.0.0.3:8443", "10.0.0.2:8443", "10.0.0.1:8443"),
            book.servers.map { it.addr },
        )
    }

    @Test
    fun capDropsLeastRecentlyUsed() {
        var book = ServerBook.Book(emptyList(), null)
        repeat(ServerBook.MAX_SERVERS + 1) { i ->
            book = ServerBook.upsert(book, entry("10.0.0.$i", 9443))
        }
        assertEquals(ServerBook.MAX_SERVERS, book.servers.size)
        assertEquals("10.0.0.${ServerBook.MAX_SERVERS}:9443", book.selected)
        assertTrue(
            "最久没用的那台被挤掉",
            book.servers.none { it.addr == "10.0.0.0:9443" },
        )
    }

    @Test
    fun encodeDecodeKeepsOrderSelectionAndFields() {
        val named = entry("10.1.1.1", 8443, name = "客户机房")
        var book = ServerBook.upsert(ServerBook.Book(emptyList(), null), own, now = 1000L)
        book = ServerBook.upsert(book, named, now = 2000L)
        val decoded = ServerBook.decode(ServerBook.encode(book))
        assertEquals(book, decoded)
        assertEquals("客户机房", decoded.selectedServer()!!.name)
        assertEquals(pin, decoded.selectedServer()!!.pin)
        assertEquals(2000L, decoded.selectedServer()!!.lastUsed)
    }

    @Test
    fun encodeUsesTheThreeEndsFieldNames() {
        val book = ServerBook.upsert(
            ServerBook.Book(emptyList(), null),
            entry("100.27.204.28", 8443, name = "生产", pin = pin),
            now = 1_766_000_000_000L,
        )
        val text = ServerBook.encode(book)
        assertTrue("字段名要与桌面/服务端同一份规格：$text", text.contains("\"schema\":1"))
        assertTrue(text.contains("\"addr\":\"100.27.204.28:8443\""))
        assertTrue(text.contains("\"name\":\"生产\""))
        assertTrue(text.contains("\"pin\":\"$pin\""))
        assertTrue("时间是 RFC3339，不是毫秒：$text", text.contains("\"last_used\":\"2025-12-"))
        assertEquals("旧形态的 host/port 两字段不再写出：$text", false, text.contains("\"host\""))
    }

    @Test
    fun decodeLegacyEntriesMigratesWithoutJudgingThemBad() {
        val text = """
            {"servers":[
              {"host":"127.0.0.1","port":9443},
              {"host":"nyc.example.com","port":8443}
            ],"selected":"nyc.example.com:8443","used":{"nyc.example.com:8443":2000,"127.0.0.1:9443":1000}}
        """.trimIndent()
        val book = ServerBook.decode(text, migratedAt = 9000L)
        assertEquals("旧记录一条都不能丢", 2, book.servers.size)
        assertEquals("旧记录没有名称", null, book.servers[0].name)
        assertEquals("旧记录没有 pin", null, book.servers[0].pin)
        assertEquals("旧记录的时间从 used 表里读回来", 2000L, book.servers[0].lastUsed)
        assertEquals("选中项照旧", "nyc.example.com:8443", book.selected)
    }

    @Test
    fun decodeLegacyEntriesWithoutTimeUsesMigrationTimeAndKeepsOrder() {
        val text = """{"servers":[{"host":"10.0.0.1","port":8443},{"host":"10.0.0.2","port":8443}]}"""
        val book = ServerBook.decode(text, migratedAt = 7777L)
        assertEquals(listOf(7777L, 7777L), book.servers.map { it.lastUsed })
        assertEquals("同时间的旧数据保持原顺序", listOf("10.0.0.1:8443", "10.0.0.2:8443"), book.servers.map { it.addr })
    }

    @Test
    fun decodeSortsByLastUsedAndKeepsSelectedAddress() {
        val text = """
            {"schema":1,"selected":"b:8443","servers":[
              {"name":"旧的","addr":"a:8443","pin":"$pin","last_used":"2026-01-01T00:00:00Z"},
              {"name":"新的","addr":"b:8443","pin":"$pin","last_used":"2026-12-01T00:00:00Z"}
            ]}
        """.trimIndent()
        val book = ServerBook.decode(text)
        assertEquals("最近用的在最上面", listOf("b:8443", "a:8443"), book.servers.map { it.addr })
        assertEquals("b:8443", book.selected)
        assertEquals("新的", book.servers[0].name)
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
    fun decodeKeepsEntryWhosePinIsMalformed() {
        val text = """{"servers":[{"addr":"10.1.1.1:8443","pin":"not-a-pin","name":"x"}]}"""
        val book = ServerBook.decode(text)
        assertEquals("写坏的 pin 不该让整台服务器消失", 1, book.servers.size)
        assertNull("读不出来的 pin 当没有", book.servers[0].pin)
        assertEquals("x", book.servers[0].name)
    }

    @Test
    fun emptyStorageMeansNoServers() {
        assertEquals(0, ServerBook.decode(null).servers.size)
        assertEquals(0, ServerBook.decode("").servers.size)
        assertNull(ServerBook.decode("{\"servers\":[]}").selected)
    }

    @Test
    fun editChangesAddressNameAndPinInPlace() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.edit(book, customer.addr, entry("nyc2.example.com", 9443, name = "客户", pin = pin))
        assertEquals("位置跟着这一行走，不重新排到表头", listOf("nyc2.example.com:9443", own.addr), book.servers.map { it.addr })
        assertEquals("当前项编辑之后仍然指向它", "nyc2.example.com:9443", book.selected)
        assertEquals("客户", book.selectedServer()!!.name)
    }

    @Test
    fun editWithEmptyPinClearsIt() {
        val book = ServerBook.upsert(ServerBook.Book(emptyList(), null), own)
        val cleared = ServerBook.edit(book, own.addr, entry("127.0.0.1", 9443, pin = null))
        assertNull("编辑里的空 pin 是「我要清掉它」，不是「没说」", cleared.selectedServer()!!.pin)
    }

    @Test
    fun editOntoExistingAddressMergesInsteadOfDuplicating() {
        var book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), customer)
        book = ServerBook.edit(book, customer.addr, own)
        assertEquals("两条同地址的条目会让删除只命中第一条，必须合并", listOf(own), book.servers)
        assertEquals(own.addr, book.selected)
    }

    @Test
    fun withPinWritesOnlyTheHandshakedEntry() {
        // 走这条路的正是「表里还没有身份」的那台（第一次连上之后由握手结果补上）。
        val unknown = ServerBook.Entry("10.9.9.9", 8443)
        val book = ServerBook.upsert(ServerBook.upsert(ServerBook.Book(emptyList(), null), own), unknown)
        assertNull("前提：这台还没有身份", book.entry(unknown.addr)!!.pin)
        val after = ServerBook.withPin(book, unknown.addr, pin)
        assertEquals("验过的身份要写回它自己那一条", pin, after.entry(unknown.addr)!!.pin)
        assertEquals("别的服务器一条都不许被改", own.pin, after.entry(own.addr)!!.pin)
    }

    @Test
    fun pinTextNormalisesAndRejectsTheWrongShape() {
        assertEquals("大写也要能存", pin, PinHex.normalize(pin.uppercase()))
        assertNull("留空就是没有 pin（允许保存、不能使用）", PinHex.normalize("   "))
        try {
            PinHex.normalize("abc")
            throw AssertionError("不是 64 位 hex 的 pin 必须当场报错，而不是落盘成一条坏记录")
        } catch (e: IllegalArgumentException) {
            assertTrue("文案要写清应该长什么样：${e.message}", e.message!!.contains("64 位十六进制"))
        }
    }
}

/**
 * 主控页「信令服务器」下拉的渲染结论（NYCD-186：从可折叠行列表改成下拉 + 添加/编辑/删除）。
 *
 * 这些断言的共同点是**界面不该再做判断**：哪一项是当前项、缺 pin 的为什么不可选、
 * 删掉当前项之后落到哪台、建议值算不算当前、表满 16 台时长什么样，全部在这里钉住。
 */
class ServerListModelTest {

    private val pin = "b7".repeat(32)
    private val recent = ConnectCode.Server("100.27.204.28", 8443)
    private val customer = ConnectCode.Server("nyc.example.com", 8443)
    private val office = ConnectCode.Server("10.0.0.5", 9443)

    /** 表里的每一台默认都有 pin：没有 pin 的那几条用例自己造。 */
    private fun bookOf(
        vararg servers: ConnectCode.Server,
        selected: String? = servers.firstOrNull()?.addr,
        pin: String? = this.pin,
    ) = ServerBook.Book(servers.map { ServerBook.Entry(it.host, it.port, pin = pin) }, selected)

    private fun dropdown(
        book: ServerBook.Book,
        suggested: ConnectCode.Server? = null,
        pinFor: (String) -> String? = { addr -> book.entry(addr)?.pin },
    ) = ServerListModel.dropdown(book, suggested, pinFor)

    @Test
    fun dropdown_labelsShowNameThenAddress() {
        val book = ServerBook.Book(
            listOf(ServerBook.Entry("10.1.1.1", 8443, name = "客户机房", pin = pin)),
            selected = "10.1.1.1:8443",
        )
        val model = dropdown(book)
        assertEquals("名称 · 地址", "客户机房 · 10.1.1.1:8443", model.options.single().label)
        assertEquals(0, model.selectedIndex)
        assertTrue(model.options.single().isCurrent)
        assertEquals("合上时显示的就是当前那台", "客户机房 · 10.1.1.1:8443", model.label)
    }

    @Test
    fun dropdown_unconfirmedServersStayVisibleAndSayHowTheyBecomeUsable() {
        val book = bookOf(recent, customer, pin = null)
        val model = dropdown(book)
        assertEquals("未确认身份也要出现在下拉里（要能选中去连，连的时候才确认）", 2, model.options.size)
        assertTrue("两项都还没确认", model.options.none { it.confirmed })
        assertTrue(
            "后缀要说清状态与出路：${model.options[0].label}",
            model.options[0].label.contains(ServerListModel.PIN_MISSING_TEXT) &&
                model.options[0].label.contains(ServerListModel.CONFIRM_ON_CONNECT),
        )
        assertTrue(
            "提示要写清连的时候先确认、确认后自动记住：${model.hint}",
            model.hint.contains(ServerListModel.CONFIRM_ON_CONNECT),
        )
    }

    @Test
    fun dropdown_manifestPinMakesAnEntrySelectable() {
        // 条目自己没有 pin，但签名 manifest 为**这个地址**签了一条：身份是有的，能选。
        val book = bookOf(recent, pin = null)
        val option = dropdown(book, pinFor = { addr -> if (addr == recent.addr) pin else null }).options.single()
        assertTrue(option.confirmed)
        assertEquals("有身份就不带那句后缀", false, option.label.contains(ServerListModel.PIN_MISSING_TEXT))
    }

    @Test
    fun dropdown_editAndDeleteNeedASelectedSavedServer() {
        val empty = dropdown(ServerBook.Book(emptyList(), null), pinFor = { null })
        assertTrue(empty.empty)
        assertEquals(ServerListModel.EMPTY_TEXT, empty.options.single().label)
        assertTrue(empty.options.single().placeholder)
        assertTrue("空表没有可编辑的条目", !empty.buttons.editEnabled)
        assertTrue("空表没有可删除的条目", !empty.buttons.deleteEnabled)
        assertTrue("禁用就要说原因：${empty.buttons.editReason}", empty.buttons.editReason!!.contains("添加"))
        assertTrue(empty.buttons.deleteReason != null)

        val book = bookOf(recent, customer, selected = customer.addr)
        val saved = dropdown(book)
        assertTrue(saved.buttons.editEnabled)
        assertTrue(saved.buttons.deleteEnabled)
        assertNull(saved.buttons.editReason)
        assertEquals("选中项的下标就是下拉的位置", customer.addr, saved.options[saved.selectedIndex].addr)
    }

    @Test
    fun dropdown_suggestionIsCurrentButNotEditableUntilSaved() {
        val model = dropdown(ServerBook.Book(emptyList(), null), recent, pinFor = { pin })
        val option = model.options.single()
        assertTrue("建议值就是当前生效的那台", option.isCurrent && option.suggested)
        assertTrue("内置配置给了身份就不必再确认", option.confirmed)
        assertTrue("不是保存过的服务器就没有编辑对象", !model.buttons.editEnabled)
        assertTrue(
            "原因要指到「保存」：${model.buttons.editReason}",
            model.buttons.editReason!!.contains("保存"),
        )
        assertTrue(model.hint.contains("（建议）"))
    }

    @Test
    fun dropdown_suggestionWithoutPinIsMarkedAndConfirmedOnConnect() {
        val model = dropdown(ServerBook.Book(emptyList(), null), recent, pinFor = { null })
        assertEquals("没有身份的建议值仍然可选（要能走首次确认）", false, model.options.single().confirmed)
        assertTrue(model.options.single().label.contains(ServerListModel.PIN_MISSING_TEXT))
        assertTrue(model.hint.contains(ServerListModel.CONFIRM_ON_CONNECT))
    }

    @Test
    fun dropdown_suggestionAlreadySavedIsNotDuplicated() {
        val book = bookOf(recent, customer, selected = customer.addr)
        val model = dropdown(book, suggested = recent)
        assertEquals("已在表里的建议值不该再多出一项", 2, model.options.size)
        assertTrue(model.options.none { it.suggested })
    }

    @Test
    fun dropdown_afterDeletingTheCurrentServerPointsAtTheNextOne() {
        val book = bookOf(recent, customer, office, selected = recent.addr)
        val after = ServerBook.remove(book, recent.addr)
        val model = dropdown(after)
        assertEquals(customer.addr, model.options[model.selectedIndex].addr)
        assertTrue(model.options[model.selectedIndex].isCurrent)
    }

    @Test
    fun dropdown_unselectedTableShowsAPlaceholderAndExplainsTheButtons() {
        val book = ServerBook.Book(
            listOf(ServerBook.Entry("10.0.0.5", 9443, pin = pin)),
            selected = null,
        )
        val model = dropdown(book)
        assertEquals("占位行排在已保存项之前", 2, model.options.size)
        assertTrue(model.options[0].placeholder)
        assertEquals(0, model.selectedIndex)
        assertTrue(!model.buttons.editEnabled && !model.buttons.deleteEnabled)
        assertTrue("原因要指到「选一台」：${model.buttons.deleteReason}", model.buttons.deleteReason!!.contains("选一台"))
    }

    @Test
    fun dropdown_fullBookListsAllSixteen() {
        var book = ServerBook.Book(emptyList(), null)
        repeat(ServerBook.MAX_SERVERS + 1) { i ->
            book = ServerBook.upsert(book, ServerBook.Entry("10.1.0.$i", 8443, pin = pin), now = 1000L + i)
        }
        val model = dropdown(book)
        assertEquals(ServerBook.MAX_SERVERS, model.options.size)
        assertEquals("10.1.0.${ServerBook.MAX_SERVERS}:8443", model.options.first().addr)
        assertTrue("最久没用的那台被挤掉", model.options.none { it.addr == "10.1.0.0:8443" })
    }

    @Test
    fun dropdownListsEverySavedServer() {
        val book = bookOf(recent, customer, office, selected = customer.addr)
        val model = dropdown(book)
        assertEquals("下拉必须列出全部已保存的服务器", 3, model.options.size)
        assertEquals(listOf(recent.addr, customer.addr, office.addr), model.options.map { it.addr })
    }

    @Test
    fun deleteOnAnUnsavedSuggestionMeansIgnore() {
        val suggestion = dropdown(ServerBook.Book(emptyList(), null), recent, pinFor = { pin })
        assertTrue("建议值不在表里，删除按钮对它是「忽略」，不能是灰的", suggestion.buttons.deleteEnabled)
        assertTrue(suggestion.buttons.deleteIsIgnore)
        assertTrue("提示要写清删除 = 忽略：${suggestion.hint}", suggestion.hint.contains("忽略"))

        val saved = dropdown(bookOf(recent), pinFor = { pin })
        assertTrue(saved.buttons.deleteEnabled)
        assertEquals("已保存条目走的是真删除", false, saved.buttons.deleteIsIgnore)
    }

    @Test
    fun ignoredSuggestionIsNotOfferedAtAll() {
        val suggested = ConnectCode.Server("100.27.204.28", 8443)
        assertNull(ServerListModel.visibleSuggestion(null, null))
        assertEquals(suggested, ServerListModel.visibleSuggestion(suggested, null))
        assertEquals("忽略的是地址，不是「永远不要建议」", suggested, ServerListModel.visibleSuggestion(suggested, "10.0.0.1:1"))
        assertNull("忽略过的地址不许再出现", ServerListModel.visibleSuggestion(suggested, suggested.addr))
        val afterIgnore = dropdown(
            ServerBook.Book(emptyList(), null),
            ServerListModel.visibleSuggestion(suggested, suggested.addr),
            pinFor = { pin },
        )
        assertTrue("忽略之后空表就是空表，不再留一条删不掉的幽灵", afterIgnore.empty)
    }

    @Test
    fun ago_coversTheBucketsTheUserCanTellApart() {
        val now = 1_700_000_000_000L
        assertEquals("刚刚", ServerListModel.ago(now - 1_000L, now))
        assertEquals("刚刚", ServerListModel.ago(now + 5_000L, now))
        assertEquals("3 分钟前", ServerListModel.ago(now - 3 * 60_000L, now))
        assertEquals("2 小时前", ServerListModel.ago(now - 2 * 3_600_000L, now))
        assertEquals("3 天前", ServerListModel.ago(now - 3 * 86_400_000L, now))
        assertEquals("很久以前", ServerListModel.ago(now - 60L * 86_400_000L, now))
    }
}
