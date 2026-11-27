package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * DecoderSlot 的单测：**这就是「切后台再回来画面永久黑」那条缺陷的判据**。
 *
 * 缺陷形态：旧代码在 surfaceDestroyed 里不拆解码器，且 launchDecoder 里有
 * `if (videoDecoder != null) return` —— 回前台拿到一个新 Surface 时既不复用（key 变了）
 * 也不再建（解码器非空），解码器就继续往已经没人显示的旧 Surface 上渲染，屏幕永久黑。
 *
 * 第二层陷阱（真机第二轮才暴露）：surface 换的时候，「新 surface 的 created」可能先于
 * 「旧 surface 的 destroyed」投递。无条件 release() 会把刚建好的解码器拆掉 —— 所以这里
 * 有 releaseIf 的乱序用例。
 *
 * MediaCodec 只能在设备上验，但「什么时候该建/该拆」是纯逻辑，必须在 JVM 单测里锁死。
 */
class DecoderSlotTest {

    private class FakeDecoder(val tag: String) {
        var closed = false
    }

    private val closed = mutableListOf<String>()
    private var created = 0
    private val slot = DecoderSlot<FakeDecoder> { decoder ->
        decoder.closed = true
        closed.add(decoder.tag)
    }

    private fun create(): FakeDecoder = FakeDecoder("d${++created}")

    private val surfaceA = Any()
    private val surfaceB = Any()

    @Test
    fun `第一次拿到 surface 时建解码器`() {
        assertTrue(slot.acquire(surfaceA) { create() })
        assertEquals(1, created)
        assertSame(surfaceA, slot.boundKey())
    }

    @Test
    fun `同一块 surface 再来一次不重建`() {
        slot.acquire(surfaceA) { create() }
        val first = slot.current()
        assertEquals(false, slot.acquire(surfaceA) { create() })
        assertEquals(1, created)
        assertSame(first, slot.current())
        assertTrue(closed.isEmpty())
    }

    @Test
    fun `surface 换了要拆旧的再建`() {
        slot.acquire(surfaceA) { create() }
        val first = slot.current()
        assertTrue(slot.acquire(surfaceB) { create() })
        assertEquals(2, created)
        assertSame(surfaceB, slot.boundKey())
        assertTrue("旧解码器必须被拆掉（否则它还在往失效 surface 渲染）", first!!.closed)
        assertEquals(listOf("d1"), closed)
    }

    @Test
    fun `surface 销毁就拆解码器`() {
        slot.acquire(surfaceA) { create() }
        val first = slot.current()
        slot.releaseIf(surfaceA)
        assertTrue(first!!.closed)
        assertNull(slot.current())
        assertNull(slot.boundKey())
    }

    @Test
    fun `拆完之后可以按新 surface 重建`() {
        slot.acquire(surfaceA) { create() }
        slot.releaseIf(surfaceA)
        assertTrue(slot.acquire(surfaceB) { create() })
        assertEquals(2, created)
        assertSame(surfaceB, slot.boundKey())
    }

    @Test
    fun `重复 release 是幂等的`() {
        slot.acquire(surfaceA) { create() }
        slot.releaseIf(surfaceA)
        slot.releaseIf(surfaceA)
        assertEquals(1, closed.size)
    }

    @Test
    fun `key 为 null 表示没有 surface，不建也不拆`() {
        assertEquals(false, slot.acquire(null) { create() })
        assertEquals(0, created)
        slot.acquire(surfaceA) { create() }
        assertEquals(false, slot.acquire(null) { create() })
        assertEquals(1, created)
        assertSame(surfaceA, slot.boundKey())
    }

    @Test
    fun `乱序回调：旧 surface 的 destroyed 晚于新 surface 的 created，不许误伤新解码器`() {
        slot.acquire(surfaceA) { create() }
        // 新 surface 先到：这里已经拆掉 A、建了 B。
        assertTrue(slot.acquire(surfaceB) { create() })
        val current = slot.current()
        // 旧 surface 的销毁通知随后才来。
        slot.releaseIf(surfaceA)
        assertSame("新解码器不能被旧 surface 的销毁通知拆掉", current, slot.current())
        assertSame(surfaceB, slot.boundKey())
        assertEquals(listOf("d1"), closed)
    }
}
