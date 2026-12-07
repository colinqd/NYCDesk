package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 直连身份的落盘（NYCD-163 任务书第 2 条：每 `host:port` 一份，能说清存哪、怎么清）。
 *
 * 用内存存储跑，但**穿过真实的 encode/decode**：落盘格式与信令侧共用 [TofuStore]，
 * 这里要证明的是「另起一个进程（= 新建一个 store 实例）也能读回同一条记录」。
 *
 * 造红：把 [DirectPinStore.put] 里的 `storage.write` 删掉，「重开也记得」「清除会落盘」两条红。
 */
class DirectPinStoreTest {

    private val pinA = "a".repeat(64)
    private val pinB = "b".repeat(64)

    @Test
    fun `按地址记、重开也记得、大小写归一`() {
        val storage = MemoryPinStorage()
        val store = DirectPinStore(storage)
        assertTrue(store.remember("192.168.1.10:7812", pinA.uppercase()))
        assertEquals(pinA, store.pinFor("192.168.1.10:7812"))

        // 另一个实例 = 下一次启动：记录必须还在。
        assertEquals(pinA, DirectPinStore(storage).pinFor("192.168.1.10:7812"))
        // 每条记录都带首次见到的时间（TofuStore 的格式），这里只验它被写下来了。
        assertTrue(storage.text!!.contains("first_seen"))
    }

    @Test
    fun `同一 pin 不再刷新时间戳，不同 pin 覆盖并可以单独忘掉`() {
        val storage = MemoryPinStorage()
        val store = DirectPinStore(storage)
        store.remember("a:1", pinA)
        assertFalse("一致时不该写一条新记录", store.remember("a:1", pinA))
        assertTrue(store.remember("a:1", pinB))
        assertEquals(pinB, store.pinFor("a:1"))

        assertTrue(store.forget("a:1"))
        assertNull(store.pinFor("a:1"))
        assertFalse("忘掉不存在的地址不算成功", store.forget("a:1"))
        assertNull("删除必须落盘", DirectPinStore(storage).pinFor("a:1"))
    }

    @Test
    fun `清除全部只清直连这一份`() {
        val storage = MemoryPinStorage()
        val store = DirectPinStore(storage)
        store.remember("a:1", pinA)
        store.remember("b:2", pinB)
        assertEquals(2, store.size())
        store.clear()
        assertEquals(0, store.size())
        assertEquals(0, DirectPinStore(storage).size())
    }

    @Test
    fun `读坏了当没有记录，但下一次连接会重新走首次确认`() {
        val storage = MemoryPinStorage("{ not json")
        val store = DirectPinStore(storage)
        assertEquals(0, store.size())
        // 关键：不是「静默沿用坏记录」，也不是崩掉 —— 重新记一条会覆盖坏内容。
        assertTrue(store.remember("a:1", pinA))
        assertEquals(pinA, DirectPinStore(storage).pinFor("a:1"))
    }
}
