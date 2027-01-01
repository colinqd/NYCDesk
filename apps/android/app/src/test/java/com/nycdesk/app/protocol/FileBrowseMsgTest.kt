package com.nycdesk.app.protocol

import org.junit.Assert.*
import org.junit.Test

/**
 * 文件管理器两条消息（schema_rev 30，NYCD-234）的线上口径。
 *
 * 这里的断言全部围绕**判别键**：会话消息是裸 JSON，对端只能看"有哪些键"来分消息。
 * 第一版没有 `reply` 键，结果生成器把空列表 `entries` 也写进请求里（列表永不省略），
 * 请求与应答逐字节相同 —— 宿主侧把请求读成了应答、处理器一次也没被调用。这条教训
 * 在这里钉成断言：请求解析出来必须是 null。
 */
class FileBrowseMsgTest {

    @Test
    fun `file_list 请求带 reply=false 与 page_token，且不会被当成应答`() {
        val json = FileBrowseMsg.listRequest("docs", "2")
        assertEquals(setOf("path", "reply", "page_token"), keys(json))
        val body = Json.parse(json) as Map<*, *>
        assertEquals(false, body["reply"])
        assertEquals("docs", body.str("path"))
        assertEquals("2", body.str("page_token"))
        // 请求方向自己解析必须是 null：宿主侧的判别顺序照抄 native（先 reply=true）。
        assertNull(FileBrowseMsg.parse(json))
    }

    @Test
    fun `file_get 请求带 offset 与 reply=false`() {
        val json = FileBrowseMsg.getRequest("docs/a.txt", 1024)
        assertEquals(setOf("path", "offset", "reply"), keys(json))
        val body = Json.parse(json) as Map<*, *>
        assertEquals(false, body["reply"])
        assertEquals(1024L, body.long("offset"))
        assertNull(FileBrowseMsg.parse(json))
    }

    @Test
    fun `file_list 应答解析出条目、根与续页 token`() {
        val json = """
            {"path":"docs","reply":true,"root":"C:/Users/tester",
             "entries":[{"name":"sub","is_dir":true,"size":0},
                        {"name":"a.txt","is_dir":false,"size":42}],
             "page_token":"2"}
        """.trimIndent()
        val parsed = FileBrowseMsg.parse(json)
        assertNotNull(parsed)
        val reply = (parsed as FileBrowseMsg.Inbound.List).reply
        assertTrue(reply.ok)
        assertTrue(reply.hasMore)
        assertEquals("docs", reply.path)
        assertEquals("C:/Users/tester", reply.root)
        assertEquals(2, reply.entries.size)
        assertTrue(reply.entries[0].isDir)
        assertEquals("a.txt", reply.entries[1].name)
        assertEquals(42L, reply.entries[1].size)
    }

    @Test
    fun `空目录也是合法应答——entries 是空表但仍然是应答`() {
        val json = """{"path":"empty","reply":true,"root":"/home/u","entries":[]}"""
        val reply = (FileBrowseMsg.parse(json) as FileBrowseMsg.Inbound.List).reply
        assertTrue(reply.ok)
        assertTrue(reply.entries.isEmpty())
        assertFalse(reply.hasMore)
    }

    @Test
    fun `file_list 失败应答带错误码，不当成空目录`() {
        val json =
            """{"path":"..","reply":true,"entries":[],"error_code":"FILE_ACCESS_DENIED","message":"escape"}"""
        val reply = (FileBrowseMsg.parse(json) as FileBrowseMsg.Inbound.List).reply
        assertFalse(reply.ok)
        assertEquals(FileBrowseMsg.ERR_ACCESS_DENIED, reply.errorCode)
        assertEquals("escape", reply.message)
    }

    @Test
    fun `file_get 失败回包按 offset 判别`() {
        val json = """{"path":"docs","offset":0,"reply":true,"error_code":"FILE_IS_DIRECTORY"}"""
        val parsed = FileBrowseMsg.parse(json) as FileBrowseMsg.Inbound.GetFailed
        assertEquals("docs", parsed.failure.path)
        assertEquals(FileBrowseMsg.ERR_IS_DIRECTORY, parsed.failure.errorCode)
    }

    @Test
    fun `路径拼接与上一级只在根前止步`() {
        assertEquals("a", FileBrowseMsg.childPath(".", "a"))
        assertEquals("a/b", FileBrowseMsg.childPath("a", "b"))
        assertEquals(".", FileBrowseMsg.parentPath("."))
        assertEquals(".", FileBrowseMsg.parentPath("a"))
        assertEquals("a", FileBrowseMsg.parentPath("a/b"))
        assertEquals(".", FileBrowseMsg.parentPath("./a"))
    }

    @Test
    fun `整机根：盘符作为首段可以进入与返回盘符列表`() {
        assertEquals("C:", FileBrowseMsg.childPath(".", "C:"))
        assertEquals("C:/Users", FileBrowseMsg.childPath("C:", "Users"))
        assertEquals(".", FileBrowseMsg.parentPath("C:"))
        assertEquals("C:", FileBrowseMsg.parentPath("C:/Users"))
        assertEquals("C:/Users", FileBrowseMsg.parentPath("C:/Users/DHL"))
    }
}
