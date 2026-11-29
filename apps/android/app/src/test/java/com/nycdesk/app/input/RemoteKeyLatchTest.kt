package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「按下过就要记得抬起」的账本（COL-86）。
 *
 * 现场是用户报的「连续 aaaa…」：主控端把 keydown 发出去了，keyup 丢了，远端系统按自动
 * 重复速率一直出那个字符。账本的作用是让「有没有可能还按着」这个问题有一个能回答的地方，
 * 而不是靠每条中断路径各自记得发一次 up。
 */
class RemoteKeyLatchTest {

    @Test
    fun downWithoutUpStaysHeld() {
        val latch = RemoteKeyLatch()
        latch.note(0x1E, isDown = true)
        assertTrue(latch.anyHeld())
        assertEquals(setOf(0x1E), latch.held)
    }

    @Test
    fun pairedUpClearsTheKey() {
        val latch = RemoteKeyLatch()
        latch.note(0x1E, isDown = true)
        latch.note(0x1E, isDown = false)
        assertFalse(latch.anyHeld())
    }

    @Test
    fun repeatedDownIsIdempotent() {
        // 连打同一个键时 down 会重复到达；账本不该因此长出一条假的「按着两个」。
        val latch = RemoteKeyLatch()
        latch.note(0x1E, isDown = true)
        latch.note(0x1E, isDown = true)
        assertEquals(1, latch.held.size)
    }

    @Test
    fun clearForgetsEverything() {
        // releaseAll 之后账本必须干净：否则中断路径会对着已经抬起的键反复补释放。
        val latch = RemoteKeyLatch()
        latch.note(0x1E, isDown = true)
        latch.note(0x2A, isDown = true)
        latch.clear()
        assertFalse(latch.anyHeld())
    }

    @Test
    fun upForUnknownKeyIsHarmless() {
        // 会话中途重连时账本是空的，此时收到 up 不该抛，也不该凭空长出一条记录。
        val latch = RemoteKeyLatch()
        latch.note(0x1E, isDown = false)
        assertFalse(latch.anyHeld())
    }
}
