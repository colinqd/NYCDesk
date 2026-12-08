package com.nycdesk.app.view

import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.ServerBook
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 添加表单的初值（NYCD-186 修复批次）：**新建必须全空白**。
 *
 * 根因（2026-12-08，用户 `.217` 真机）：新建表单把「当前服务器 / 当前连接目标」预填进地址框，
 * 于是一按添加就落在**同一个地址**上；`upsert` 按地址合并，表永远只有一条 —— 表现就是
 * 「下拉只显示一条」「添加会覆盖其他的信息」。所以初值只能是空串，占位提示留在 hint 里。
 */
class FormDefaultsTest {

    @Test
    fun newServerFormIsCompletelyBlank() {
        val fields = FormDefaults.server(existing = null)
        assertEquals("新建时名称必须为空串", "", fields.name)
        assertEquals("新建时地址必须为空串（预填当前服务器就是这次 bug 的根因）", "", fields.addr)
        assertEquals("新建时 pin 必须为空串", "", fields.pin)
    }

    @Test
    fun editingAServerPrefillsThatEntryOnly() {
        val entry = ServerBook.Entry("10.0.0.5", 8443, name = "客户机房", pin = "ab".repeat(32))
        val fields = FormDefaults.server(entry)
        assertEquals("客户机房", fields.name)
        assertEquals("10.0.0.5:8443", fields.addr)
        assertEquals("ab".repeat(32), fields.pin)
    }

    @Test
    fun newDirectFormIsCompletelyBlank() {
        val fields = FormDefaults.directTarget(existing = null)
        assertEquals("新建时名称必须为空串", "", fields.name)
        assertEquals("新建时地址必须为空串（不许预填连接框里的值）", "", fields.host)
        assertEquals("新建时端口必须为空串（默认值只放 hint）", "", fields.port)
    }

    @Test
    fun editingADirectTargetPrefillsThatEntryOnly() {
        val entry = DirectTargetBook.Entry("192.168.1.10", 7812, name = "客厅")
        val fields = FormDefaults.directTarget(entry)
        assertEquals("客厅", fields.name)
        assertEquals("192.168.1.10", fields.host)
        assertEquals("7812", fields.port)
    }

    @Test
    fun theOldPrefillIsWhatCollapsedTheList() {
        // 这条用例把因果钉死：只要「添加」落到同一个地址上，upsert 按地址合并 → 永远一条。
        // 修复后表单是空白的，三个不同地址自然共存（下一半断言）。
        val pin = "cd".repeat(32)
        var collapsed = ServerBook.Book(emptyList(), null)
        repeat(3) { i ->
            collapsed = ServerBook.upsert(collapsed, ServerBook.Entry("10.9.9.9", 8443, name = "n$i", pin = pin), now = i + 1L)
        }
        assertEquals("同一地址三次添加只剩一条（用户看到的「只显示一条」）", 1, collapsed.servers.size)
        assertTrue("名称被最后一次覆盖（用户看到的「添加会覆盖」）", collapsed.servers.single().name == "n2")

        var proper = ServerBook.Book(emptyList(), null)
        for (i in 1..3) {
            proper = ServerBook.upsert(proper, ServerBook.Entry("10.0.0.$i", 8443, name = "n$i", pin = pin), now = i + 1L)
        }
        assertEquals("三个不同地址必须都在", 3, proper.servers.size)
    }
}
