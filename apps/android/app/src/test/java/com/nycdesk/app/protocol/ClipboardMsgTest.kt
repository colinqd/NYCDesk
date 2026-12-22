package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 剪贴板三条消息的线上口径（schema_rev 34，id 65..67）。
 *
 * 断言围绕**键集合**与**判别顺序**：会话消息是裸 JSON，对端只能看"有哪些键"来判别。
 * `clipboard_data` 也带 seq/format，判别顺序错了会被当成 `clipboard_get` —— 表现是
 * "对端一直在要内容，而内容永远到不了"。
 */
class ClipboardMsgTest {

    private fun keys(json: String): Set<String> =
        (Json.parse(json) as Map<*, *>).keys.map { it as String }.toSet()

    private fun body(json: String): Map<*, *> = Json.parse(json) as Map<*, *>

    @Test
    fun `通知只带格式，不带内容`() {
        val json = ClipboardMsg.notice(
            ClipboardMsg.Notice(seq = 7, formats = listOf(ClipboardMsg.Format.TEXT), textBytes = 12),
        )
        assertEquals(setOf("seq", "formats", "text_bytes"), keys(json))
        assertEquals(ClipboardMsg.CLIPBOARD, ClipboardMsg.classify(body(json)))
    }

    @Test
    fun `空剪贴板是合法的：formats 空表，不写零值提示`() {
        val json = ClipboardMsg.notice(ClipboardMsg.Notice(seq = 1, formats = emptyList()))
        assertEquals(setOf("seq", "formats"), keys(json))
        val parsed = ClipboardMsg.parseNotice(body(json))!!
        assertTrue(parsed.formats.isEmpty())
    }

    @Test
    fun `敏感标记只在 true 时写出`() {
        val plain = ClipboardMsg.notice(ClipboardMsg.Notice(seq = 1, formats = listOf(ClipboardMsg.Format.TEXT)))
        assertTrue(!keys(plain).contains("sensitive"))
        val sensitive = ClipboardMsg.notice(
            ClipboardMsg.Notice(seq = 1, formats = listOf(ClipboardMsg.Format.TEXT), sensitive = true),
        )
        assertTrue(keys(sensitive).contains("sensitive"))
    }

    @Test
    fun `get 与 data 的判别靠载荷键`() {
        val get = ClipboardMsg.get(ClipboardMsg.Get(seq = 3, format = ClipboardMsg.Format.TEXT))
        assertEquals(setOf("seq", "format"), keys(get))
        assertEquals(ClipboardMsg.CLIPBOARD_GET, ClipboardMsg.classify(body(get)))

        val data = ClipboardMsg.data(
            ClipboardMsg.Data(
                seq = 3,
                format = ClipboardMsg.Format.TEXT,
                offset = 0,
                total = 5,
                isFinal = true,
                text = "hello",
            ),
        )
        assertEquals(ClipboardMsg.CLIPBOARD_DATA, ClipboardMsg.classify(body(data)))
    }

    @Test
    fun `失败应答不带载荷，只带 error_code`() {
        val json = ClipboardMsg.data(
            ClipboardMsg.Data(
                seq = 3,
                format = ClipboardMsg.Format.PNG,
                offset = 0,
                total = 0,
                isFinal = true,
                errorCode = "CLIPBOARD_STALE",
                message = "clipboard changed",
            ),
        )
        val parsed = ClipboardMsg.parseData(body(json))!!
        assertEquals("CLIPBOARD_STALE", parsed.errorCode)
        assertTrue(parsed.bytes.isEmpty())
        assertEquals(ClipboardMsg.CLIPBOARD_DATA, ClipboardMsg.classify(body(json)))
    }

    @Test
    fun `字节载荷走 base64 往返`() {
        val bytes = ByteArray(300) { (it % 251).toByte() }
        val json = ClipboardMsg.data(
            ClipboardMsg.Data(
                seq = 1,
                format = ClipboardMsg.Format.PNG,
                offset = 0,
                total = bytes.size.toLong(),
                isFinal = true,
                bytes = bytes,
            ),
        )
        val parsed = ClipboardMsg.parseData(body(json))!!
        assertTrue(parsed.bytes.contentEquals(bytes))
    }

    @Test
    fun `文本分块切点落在 UTF-8 字符边界上`() {
        // 每个汉字 3 字节；块上限 64 KiB 不是 3 的倍数，所以朴素切法一定会切开一个汉字。
        val text = "汉".repeat(ClipboardMsg.CHUNK_BYTES / 3 + 100)
        val chunks = ClipboardMsg.chunkText(text)
        assertTrue(chunks.size > 1)
        // 每一块自己必须是合法 UTF-8：把块重新编码再解码，长度不变。
        for (chunk in chunks) {
            val bytes = chunk.toByteArray(Charsets.UTF_8)
            assertEquals(chunk, String(bytes, Charsets.UTF_8))
        }
        assertEquals(text, chunks.joinToString(""))
    }

    @Test
    fun `字节分块拼回去与原文一致`() {
        val bytes = ByteArray(ClipboardMsg.CHUNK_BYTES * 2 + 17) { (it % 251).toByte() }
        val chunks = ClipboardMsg.chunkBytes(bytes)
        assertEquals(3, chunks.size)
        assertEquals(bytes.size, chunks.sumOf { it.size })
        assertTrue(chunks.reduce { a, b -> a + b }.contentEquals(bytes))
    }

    @Test
    fun `文件族与剪贴板族互不认领`() {
        val offer = body("""{"transfer_id":"t1","direction":"client_to_host","name":"a","size":1,"sha256":"x"}""")
        assertNull(ClipboardMsg.classify(offer))
    }
}
