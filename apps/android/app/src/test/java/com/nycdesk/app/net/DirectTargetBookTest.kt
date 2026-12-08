package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * 直连目标列表（NYCD-186）：主控页「直连」分段下拉里的那些「被控端地址:端口」。
 *
 * 与 [ServerBookTest] 同一套契约（MRU、上限、选中项存地址），差别只有一个：这里**没有 pin**。
 * 直连身份本来就在 `DirectPinStore` 里按地址一条，目标列表只管「连过哪几台」，
 * 所以它不该、也不能承担「这台能不能用」的判据。
 */
class DirectTargetBookTest {

    private val lan = entry("192.168.1.10", 7812)
    private val office = entry("10.0.0.8", 9000)

    private fun entry(host: String, port: Int, name: String? = null, lastUsed: Long = 0L) =
        DirectTargetBook.Entry(host, port, name, lastUsed)

    private fun book(vararg entries: DirectTargetBook.Entry) =
        DirectTargetBook.Book(entries.toList(), entries.firstOrNull()?.addr)

    @Test
    fun upsertAddsAndSelects() {
        val after = DirectTargetBook.upsert(DirectTargetBook.Book(emptyList(), null), lan)
        assertEquals(1, after.targets.size)
        assertEquals("192.168.1.10:7812", after.selected)
        assertEquals(lan, after.selectedTarget())
    }

    @Test
    fun upsertMovesRecentlyUsedToFront() {
        var after = DirectTargetBook.upsert(DirectTargetBook.Book(emptyList(), null), lan)
        after = DirectTargetBook.upsert(after, office)
        assertEquals("最近连过的排最前", listOf(office, lan), after.targets)
        after = DirectTargetBook.upsert(after, lan, now = 1000L)
        assertEquals("再连一次就回到表头", listOf(lan.addr, office.addr), after.targets.map { it.addr })
        assertEquals("同一台不许重复出现", 2, after.targets.size)
        assertEquals("192.168.1.10:7812", after.selected)
        assertEquals(1000L, after.targets.first().lastUsed)
    }

    @Test
    fun upsertWithoutNameKeepsTheExistingOne() {
        val named = entry("192.168.1.10", 7812, name = "客厅那台")
        var after = DirectTargetBook.upsert(DirectTargetBook.Book(emptyList(), null), named)
        // 连接成功后自动记一笔时是拿不到名称的：不能因此把用户起的名字抹掉。
        after = DirectTargetBook.upsert(after, entry("192.168.1.10", 7812), now = 500L)
        assertEquals("客厅那台", after.selectedTarget()!!.name)
        assertEquals(500L, after.selectedTarget()!!.lastUsed)
    }

    @Test
    fun threeDifferentTargetsStayThreeInRecencyOrder() {
        var after = DirectTargetBook.Book(emptyList(), null)
        for (i in 1..3) after = DirectTargetBook.upsert(after, entry("10.0.0.$i", 7812), now = i.toLong())
        assertEquals("添加是追加，不是覆盖", 3, after.targets.size)
        assertEquals(
            listOf("10.0.0.3:7812", "10.0.0.2:7812", "10.0.0.1:7812"),
            after.targets.map { it.addr },
        )
    }

    @Test
    fun capDropsLeastRecentlyUsed() {
        var after = DirectTargetBook.Book(emptyList(), null)
        repeat(DirectTargetBook.MAX_TARGETS + 1) { i ->
            after = DirectTargetBook.upsert(after, entry("10.0.0.$i", 7812))
        }
        assertEquals(DirectTargetBook.MAX_TARGETS, after.targets.size)
        assertEquals("10.0.0.${DirectTargetBook.MAX_TARGETS}:7812", after.selected)
        assertTrue("最久没连的那台被挤掉", after.targets.none { it.addr == "10.0.0.0:7812" })
    }

    @Test
    fun removeSelectedFallsBackToMostRecentlyUsed() {
        var after = book(office, lan)
        after = DirectTargetBook.remove(after, office.addr)
        assertEquals("删当前项要落到下一台（表头 = 最近连过）", lan.addr, after.selected)
        after = DirectTargetBook.remove(after, lan.addr)
        assertTrue(after.targets.isEmpty())
        assertNull("表空了就不该还指着一台", after.selected)
        assertNull(after.selectedTarget())
    }

    @Test
    fun removeOtherKeepsSelection() {
        var after = book(office, lan)
        after = DirectTargetBook.remove(after, lan.addr)
        assertEquals(office.addr, after.selected)
    }

    @Test
    fun selectIgnoresAddressesThatAreNotInTheBook() {
        val after = book(office, lan)
        assertEquals(lan.addr, DirectTargetBook.select(after, lan.addr).selected)
        assertEquals("不在表里的地址原样返回，界面照旧", office.addr, DirectTargetBook.select(after, "1.2.3.4:1").selected)
    }

    @Test
    fun editChangesAddressInPlace() {
        val after = DirectTargetBook.edit(
            DirectTargetBook.Book(listOf(office, lan), selected = lan.addr),
            lan.addr,
            entry("192.168.1.20", 7812, name = "换过地址"),
        )
        assertEquals("位置跟着这一行走，不重新排到表头", listOf(office.addr, "192.168.1.20:7812"), after.targets.map { it.addr })
        assertEquals("当前项编辑之后仍然指向它", "192.168.1.20:7812", after.selected)
        assertEquals("换过地址", after.selectedTarget()!!.name)
    }

    @Test
    fun editOntoAnotherEntrysAddressMerges() {
        val after = DirectTargetBook.edit(book(office, lan), lan.addr, office)
        assertEquals("两条同地址的条目会让删除只命中第一条，必须合并", listOf(office), after.targets)
        assertEquals(office.addr, after.selected)
    }

    @Test
    fun encodeDecodeRoundTripKeepsOrderNameAndTime() {
        var after = DirectTargetBook.upsert(DirectTargetBook.Book(emptyList(), null), lan, now = 1000L)
        after = DirectTargetBook.upsert(after, entry("10.0.0.8", 9000, name = "办公室"), now = 2000L)
        val decoded = DirectTargetBook.decode(DirectTargetBook.encode(after))
        assertEquals(after, decoded)
        assertEquals("办公室", decoded.selectedTarget()!!.name)
        assertEquals(2000L, decoded.selectedTarget()!!.lastUsed)
    }

    @Test
    fun encodeUsesTheSameShapeAsTheServerBook() {
        val text = DirectTargetBook.encode(
            DirectTargetBook.upsert(
                DirectTargetBook.Book(emptyList(), null),
                entry("192.168.1.10", 7812, name = "客厅"),
                now = 1_766_000_000_000L,
            ),
        )
        assertTrue("字段名与服务器列表同一份规格：$text", text.contains("\"schema\":1"))
        assertTrue(text.contains("\"targets\":["))
        assertTrue(text.contains("\"addr\":\"192.168.1.10:7812\""))
        assertTrue(text.contains("\"name\":\"客厅\""))
        assertTrue("时间是 RFC3339，不是毫秒：$text", text.contains("\"last_used\":\"2025-12-"))
    }

    @Test
    fun decodeMigratesLegacyEntriesWithoutJudgingThemBad() {
        val text = """
            {"targets":[
              {"host":"192.168.1.10","port":7812},
              {"host":"10.0.0.8","port":9000}
            ],"selected":"10.0.0.8:9000","used":{"10.0.0.8:9000":2000,"192.168.1.10:7812":1000}}
        """.trimIndent()
        val after = DirectTargetBook.decode(text, migratedAt = 9000L)
        assertEquals("旧记录一条都不能丢", 2, after.targets.size)
        assertEquals("旧记录没有名称", null, after.targets[0].name)
        assertEquals("时间从旧 used 表里读回来", 2000L, after.targets[0].lastUsed)
        assertEquals("最近用的在最上面", listOf("10.0.0.8:9000", "192.168.1.10:7812"), after.targets.map { it.addr })
        assertEquals("选中项照旧", "10.0.0.8:9000", after.selected)
    }

    @Test
    fun decodeAcceptsLegacyPlainAddressList() {
        val text = """{"targets":["192.168.1.10:7812","[fe80::1]:9000"]}"""
        val after = DirectTargetBook.decode(text, migratedAt = 77L)
        assertEquals(2, after.targets.size)
        assertEquals("[fe80::1]:9000", after.targets[1].addr)
        assertEquals("没有时间时用迁移时刻补上", 77L, after.targets[0].lastUsed)
    }

    @Test
    fun decodeSkipsBadEntriesAndSurvivesGarbage() {
        val text = """
            {"targets":[
              {"host":"192.168.1.10","port":7812},
              {"host":"bad host","port":1},
              {"host":"x.example","port":70000},
              {"host":"192.168.1.10","port":7812},
              "192.168.1.10:7812",
              {"addr":"nonsense"},
              "oops"
            ],"selected":"x.example:70000"}
        """.trimIndent()
        val after = DirectTargetBook.decode(text)
        assertEquals("坏条目逐条跳过、重复项只留一条", 1, after.targets.size)
        assertNull("选中项已经不在表里时必须是 null", after.selected)
        assertTrue("读写坏的文件当空表，不许崩", DirectTargetBook.decode("not json").targets.isEmpty())
        assertTrue(DirectTargetBook.decode("[1,2,3]").targets.isEmpty())
        assertTrue(DirectTargetBook.decode(null).targets.isEmpty())
    }

    @Test
    fun ipv6TargetsKeepBracketsThroughStorage() {
        var after = DirectTargetBook.upsert(DirectTargetBook.Book(emptyList(), null), entry("fe80::1", 9000))
        assertEquals("[fe80::1]:9000", after.selected)
        after = DirectTargetBook.decode(DirectTargetBook.encode(after))
        assertEquals("[fe80::1]:9000", after.selectedTarget()!!.addr)
        assertEquals("键是大写还是小写都认同一台", 1, DirectTargetBook.decode(
            """{"targets":[{"addr":"[FE80::1]:9000"}],"selected":"[fe80::1]:9000"}""",
        ).targets.size)
    }

    @Test
    fun fromInputValidatesPortAndHostWithOneSentence() {
        val entry = DirectTargetBook.fromInput(" 客厅 ", " 192.168.1.10 ", " 7812 ")
        assertEquals("客厅", entry.name)
        assertEquals("192.168.1.10:7812", entry.addr)
        assertNull("名称留空就是没有名称，而不是空字符串", DirectTargetBook.fromInput(null, "10.0.0.1", "80").name)

        assertRefused("192.168.1.10", "70000") { it.contains("端口越界") }
        assertRefused("192.168.1.10", "0") { it.contains("端口越界") }
        assertRefused("192.168.1.10", "") { it.contains("端口") }
        assertRefused("", "7812") { it.contains("地址") }
        assertRefused("bad host", "7812") { it.contains("不合法") }
    }

    private fun assertRefused(host: String, port: String, match: (String) -> Boolean) {
        try {
            DirectTargetBook.fromInput(null, host, port)
            fail("（$host,$port）应当被拒绝")
        } catch (e: DirectAddress.FormatException) {
            assertTrue("文案要能照做：${e.message}", match(e.message ?: ""))
        }
    }
}

/**
 * 直连目标下拉的渲染结论（NYCD-186）：下拉里有哪几项、选中哪一项、三个按钮能不能按。
 *
 * 与信令那一块同理：判据只在这里，Activity 拿到结论就画。
 */
class DirectTargetListModelTest {

    private val lan = DirectTargetBook.Entry("192.168.1.10", 7812)
    private val office = DirectTargetBook.Entry("10.0.0.8", 9000, name = "办公室")

    private fun bookOf(vararg entries: DirectTargetBook.Entry, selected: String? = entries.firstOrNull()?.addr) =
        DirectTargetBook.Book(entries.toList(), selected)

    private fun built(vararg entries: DirectTargetBook.Entry, selected: String? = entries.firstOrNull()?.addr) =
        DirectTargetListModel.build(bookOf(*entries, selected = selected))

    @Test
    fun targetsAreListedInRecencyOrderWithCurrentMarker() {
        val model = built(office, lan)
        assertEquals(listOf(office.addr, lan.addr), model.options.map { it.addr })
        assertEquals("选中项只有一行", listOf(true, false), model.options.map { it.isCurrent })
        assertEquals(0, model.selectedIndex)
        assertEquals("办公室 · 10.0.0.8:9000", model.options[0].label)
        assertEquals("没有名称就显示地址", "192.168.1.10:7812", model.options[1].label)
        assertTrue(
            "下拉合上时显示的就是当前那台：${model.options[model.selectedIndex].label}",
            model.options[model.selectedIndex].label.startsWith("办公室"),
        )
    }

    @Test
    fun noSavedTargetsOffersAnActionAndDisablesEditing() {
        val model = DirectTargetListModel.build(DirectTargetBook.Book(emptyList(), null))
        assertEquals(1, model.options.size)
        assertTrue(model.options[0].placeholder)
        assertEquals(DirectTargetListModel.EMPTY_TEXT, model.options[0].label)
        assertEquals(0, model.selectedIndex)
        assertTrue("空表没有可编辑的对象", model.buttons.editEnabled.not())
        assertTrue("空表没有可删除的对象", model.buttons.deleteEnabled.not())
        assertTrue("禁用就要说原因：${model.buttons.editReason}", model.buttons.editReason!!.contains("添加"))
        assertTrue(model.hint.contains("添加"))
    }

    @Test
    fun savedTargetEnablesEditAndDelete() {
        val model = built(office, lan)
        assertTrue(model.buttons.editEnabled)
        assertTrue(model.buttons.deleteEnabled)
        assertNull(model.buttons.editReason)
        assertNull(model.buttons.deleteReason)
        assertTrue("要说明选中的那台就是连接目标：${model.hint}", model.hint.contains("连接目标"))
    }

    @Test
    fun deletingTheCurrentTargetFallsBackToTheNextOne() {
        val after = DirectTargetBook.remove(bookOf(office, lan), office.addr)
        val model = DirectTargetListModel.build(after)
        assertEquals(lan.addr, model.options.first { it.isCurrent }.addr)
        assertEquals(0, model.selectedIndex)
        assertTrue(model.buttons.editEnabled)
    }

    @Test
    fun unselectedButSavedTargetsExplainWhyButtonsAreOff() {
        val model = DirectTargetListModel.build(bookOf(office, lan, selected = null))
        assertEquals("没有选中项时要有一个占位行", DirectTargetListModel.UNSELECTED_TEXT, model.options[0].label)
        assertTrue(model.options[0].placeholder)
        assertEquals("占位行排在已保存项之前", office.addr, model.options[1].addr)
        assertEquals(0, model.selectedIndex)
        assertTrue(model.buttons.editEnabled.not())
        assertTrue(model.buttons.deleteEnabled.not())
        assertTrue("禁用就要说原因：${model.buttons.deleteReason}", model.buttons.deleteReason!!.contains("选一台"))
    }

    @Test
    fun everySavedTargetIsSelectable() {
        val model = built(office, lan)
        assertTrue("直连目标没有 pin 这一层身份，全部可选", model.options.all { !it.placeholder })
    }
}
