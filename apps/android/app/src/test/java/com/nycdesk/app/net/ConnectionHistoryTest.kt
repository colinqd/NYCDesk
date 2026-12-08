package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 连接历史（NYCD-186）：设置页三张角色卡删掉之后，主控页的「连过哪几台」由这份记录承担。
 *
 * 两条硬约束：
 *   1. 只记**能解释结果**的四样东西（目标 / 方式 / 时间 / 结果），配对码与 pin 一律不落盘 ——
 *      它们一个是进门凭证、一个是身份材料，抄进一份「历史」里等于给它们造了第二个副本；
 *   2. 坏文件当空表：历史是辅助信息，读不出来不该让主控页打不开。
 */
class ConnectionHistoryTest {

    private val t0 = 1_700_000_000_000L

    private fun entry(target: String, at: Long, mode: ConnectionHistory.Mode = ConnectionHistory.Mode.DIRECT) =
        ConnectionHistory.Entry(target, mode, at, ConnectionHistory.Result.SUCCESS)

    @Test
    fun recordPutsTheNewestFirst() {
        var entries = emptyList<ConnectionHistory.Entry>()
        entries = ConnectionHistory.record(entries, "192.168.1.10:7812", ConnectionHistory.Mode.DIRECT, ConnectionHistory.Result.SUCCESS, t0)
        entries = ConnectionHistory.record(entries, "10.0.0.8:8443", ConnectionHistory.Mode.SIGNALING, ConnectionHistory.Result.FAILED, t0 + 1)
        assertEquals(listOf("10.0.0.8:8443", "192.168.1.10:7812"), entries.map { it.target })
        assertEquals(ConnectionHistory.Mode.SIGNALING, entries[0].mode)
        assertEquals(ConnectionHistory.Result.FAILED, entries[0].result)
    }

    @Test
    fun recordCapsAtFiftyDroppingTheOldest() {
        var entries = emptyList<ConnectionHistory.Entry>()
        repeat(ConnectionHistory.MAX_ENTRIES + 5) { i ->
            entries = ConnectionHistory.record(
                entries, "10.0.0.$i:7812", ConnectionHistory.Mode.DIRECT, ConnectionHistory.Result.SUCCESS, t0 + i,
            )
        }
        assertEquals(ConnectionHistory.MAX_ENTRIES, entries.size)
        assertEquals("最新那条在最前", "10.0.0.${ConnectionHistory.MAX_ENTRIES + 4}:7812", entries.first().target)
        assertEquals("最旧的五条被挤掉", "10.0.0.5:7812", entries.last().target)
    }

    @Test
    fun encodeDecodeRoundTripKeepsOrderAndFields() {
        var entries = emptyList<ConnectionHistory.Entry>()
        entries = ConnectionHistory.record(entries, "192.168.1.10:7812", ConnectionHistory.Mode.DIRECT, ConnectionHistory.Result.SUCCESS, t0)
        entries = ConnectionHistory.record(entries, "100.27.204.28:8443", ConnectionHistory.Mode.SIGNALING, ConnectionHistory.Result.FAILED, t0 + 2000)
        assertEquals(entries, ConnectionHistory.decode(ConnectionHistory.encode(entries)))
    }

    @Test
    fun encodedHistoryCarriesNoPairingCodeOrPin() {
        val text = ConnectionHistory.encode(
            listOf(
                ConnectionHistory.Entry(
                    "192.168.1.10:7812",
                    ConnectionHistory.Mode.DIRECT,
                    1_766_000_000_000L,
                    ConnectionHistory.Result.FAILED,
                ),
            ),
        )
        assertTrue("字段名要能读：$text", text.contains("\"target\":\"192.168.1.10:7812\""))
        assertTrue(text.contains("\"mode\":\"direct\""))
        assertTrue(text.contains("\"result\":\"failed\""))
        assertTrue("时间是 RFC3339：$text", text.contains("\"at\":\"2025-12-"))
        assertEquals("不许出现 pin 字段：$text", false, text.contains("\"pin\""))
        assertEquals("不许出现配对码字段：$text", false, text.contains("\"code\""))
    }

    @Test
    fun decodeSortsByTimeAndSkipsBadEntries() {
        val text = """
            {"schema":1,"entries":[
              {"target":"old:1","mode":"direct","result":"success","at":"2026-01-01T00:00:00Z"},
              {"target":"new:2","mode":"signaling","result":"failed","at":"2026-12-01T00:00:00Z"},
              {"target":"bad:3","mode":"telepathy","result":"success","at":"2026-12-01T00:00:00Z"},
              {"target":"bad:4","mode":"direct","result":"maybe","at":"2026-12-01T00:00:00Z"},
              {"target":"","mode":"direct","result":"success","at":"2026-12-01T00:00:00Z"},
              "oops"
            ]}
        """.trimIndent()
        val entries = ConnectionHistory.decode(text)
        assertEquals("坏条目逐条跳过", 2, entries.size)
        assertEquals(listOf("new:2", "old:1"), entries.map { it.target })
    }

    @Test
    fun decodeTreatsGarbageAsEmpty() {
        assertTrue(ConnectionHistory.decode(null).isEmpty())
        assertTrue(ConnectionHistory.decode("").isEmpty())
        assertTrue(ConnectionHistory.decode("not json").isEmpty())
        assertTrue(ConnectionHistory.decode("{\"entries\":\"nope\"}").isEmpty())
    }

    @Test
    fun entryCannotSmuggleAWholeConnectionString() {
        val entries = ConnectionHistory.record(
            emptyList(),
            "ABCD-1234@192.168.1.10:7812",
            ConnectionHistory.Mode.DIRECT,
            ConnectionHistory.Result.SUCCESS,
            t0,
        )
        assertEquals("配对码要是跟着连接串进来，就会在历史里留一份副本", "192.168.1.10:7812", entries.single().target)
        assertEquals("空目标不记", 0, ConnectionHistory.record(emptyList(), " ", ConnectionHistory.Mode.DIRECT, ConnectionHistory.Result.SUCCESS, t0).size)
    }
}

/**
 * 历史区块的渲染结论：哪些行、什么顺序、空态写什么、清空按钮在不在。
 */
class ConnectionHistoryModelTest {

    private val now = 1_700_000_000_000L

    private val entries = listOf(
        ConnectionHistory.Entry("192.168.1.10:7812", ConnectionHistory.Mode.DIRECT, now - 3 * 60_000L, ConnectionHistory.Result.SUCCESS),
        ConnectionHistory.Entry("100.27.204.28:8443", ConnectionHistory.Mode.SIGNALING, now - 2 * 3_600_000L, ConnectionHistory.Result.FAILED),
    )

    @Test
    fun rowsShowTargetModeResultAndTime() {
        val model = ConnectionHistoryModel.outbound(entries, now)
        assertEquals(2, model.rows.size)
        assertEquals("192.168.1.10:7812", model.rows[0].target)
        assertEquals(
            "直连 · 3 分钟前 · 成功",
            model.rows[0].subtitle,
        )
        assertEquals("信令服务器 · 2 小时前 · 失败", model.rows[1].subtitle)
        assertTrue("失败行要给界面一个可区分的标记", model.rows[1].failed)
        assertEquals(false, model.rows[0].failed)
        assertTrue(model.clearEnabled)
        assertEquals(false, model.empty)
    }

    @Test
    fun emptyHistoryOffersNoClearButton() {
        val model = ConnectionHistoryModel.outbound(emptyList(), now)
        assertTrue(model.empty)
        assertEquals(ConnectionHistoryModel.EMPTY_TEXT, model.emptyText)
        assertEquals("没有数据可清就不要给一个假按钮", false, model.clearEnabled)
        assertTrue(model.rows.isEmpty())
    }

    @Test
    fun inboundHistorySaysItIsUnsupportedAndOffersNoClear() {
        val model = ConnectionHistoryModel.inbound(emptyList(), now, supported = false)
        assertTrue(model.empty)
        assertEquals(ConnectionHistoryModel.INBOUND_UNSUPPORTED_TEXT, model.emptyText)
        assertEquals(false, model.clearEnabled)
        assertTrue(model.rows.isEmpty())
    }

    @Test
    fun eachPageCarriesItsOwnHistoryBlock() {
        val source = File("src/main/java/com/nycdesk/app/MainActivity.kt").readText()
        assertTrue("主控页要有历史行列表", source.contains("connectionHistoryBox"))
        assertEquals("清空按钮只有主控页那一处", 1, source.split("connectionClearAction = ").size - 1)
        assertTrue("主控页要二次确认后再清", source.contains("confirmClearConnectionHistory"))
        assertTrue(
            "被控页那块走的是「未支持」分支（没有可清的数据就不给按钮）",
            source.contains("ConnectionHistoryModel.inbound(emptyList()"),
        )
    }

    @Test
    fun inboundHistoryWorksWhenTheCapabilityLands() {
        val model = ConnectionHistoryModel.inbound(entries, now, supported = true)
        assertEquals(2, model.rows.size)
        assertTrue(model.clearEnabled)
        assertEquals(false, model.empty)
    }
}
