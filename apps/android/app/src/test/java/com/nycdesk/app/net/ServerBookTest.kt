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
}
