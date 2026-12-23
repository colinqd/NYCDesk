package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 会话内文件族 ↔ 独立文件通道的切换口径。
 *
 * 这条切换是**静默**的：切错了功能不会消失，只是文件又开始和画面抢同一条链路 ——
 * 而用户看到的只是"传大文件时画面卡"。所以每一条分支都在这里钉住。
 */
class SwitchingFileTransportTest {

    private class FakeTransport(private val tag: String) : FileTransport {
        var controls = 0
        var bulks = 0
        var closed = false

        override fun sendControl(json: String): Boolean {
            controls++
            return !closed
        }

        override fun sendBulk(json: String): Boolean {
            bulks++
            return !closed
        }

        override fun inputPending(): Boolean = tag == "session"

        override fun linkBytesPerSecond(): Long = if (tag == "session") 1_000L else 2_000L
    }

    @Test
    fun `默认走会话内文件族`() {
        val session = FakeTransport("session")
        val switching = SwitchingFileTransport(session)
        assertFalse(switching.onFileChannel)
        assertTrue(switching.sendControl("{}"))
        assertEquals(1, session.controls)
        // 会话通道上文件块要给输入让路。
        assertTrue(switching.inputPending())
    }

    @Test
    fun `文件通道连上之后发送都走它，且不再给输入让路`() {
        val session = FakeTransport("session")
        val channel = FakeTransport("channel")
        val switching = SwitchingFileTransport(session)
        switching.useFileChannel(channel)

        assertTrue(switching.onFileChannel)
        assertTrue(switching.sendBulk("{}"))
        assertEquals(1, channel.bulks)
        assertEquals(0, session.bulks)
        // 独立连接上没有输入帧要抢路 —— 这正是这条通道存在的理由。
        assertFalse(switching.inputPending())
        assertEquals(2_000L, switching.linkBytesPerSecond())
    }

    @Test
    fun `文件通道断了退回会话内文件族，功能不消失`() {
        val session = FakeTransport("session")
        val channel = FakeTransport("channel")
        val switching = SwitchingFileTransport(session)
        switching.useFileChannel(channel)
        switching.fallBackToSession()

        assertFalse(switching.onFileChannel)
        assertTrue(switching.sendBulk("{}"))
        assertEquals(1, session.bulks)
        // 退回之后**不再**往文件通道写：那条连接已经断了，写进去只会静默丢帧。
        assertEquals(0, channel.bulks)
    }

    @Test
    fun `旧文件通道晚些断开不会把新通道打回会话`() {
        val session = FakeTransport("session")
        val old = FakeTransport("old")
        val fresh = FakeTransport("fresh")
        val switching = SwitchingFileTransport(session)
        switching.useFileChannel(old)
        switching.useFileChannel(fresh)

        // 旧通道的 onClosed 晚到：它已经不在 active 上了，回退必须被忽略。
        switching.fallBackToSession(old)

        assertTrue("新通道必须仍然是 active", switching.onFileChannel)
        assertTrue(switching.sendBulk("{}"))
        assertEquals(1, fresh.bulks)
        assertEquals(0, session.bulks)

        // 反向证据：当前通道自己断开时仍然要退回会话通道。
        switching.fallBackToSession(fresh)
        assertFalse(switching.onFileChannel)
        assertTrue(switching.sendBulk("{}"))
        assertEquals(1, session.bulks)
    }
}
