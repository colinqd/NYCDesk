package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.io.ByteArrayInputStream

/**
 * 待取回包队列（[SessionClient] 的 `pending`）的上限与推送就地消费（F-13）。
 *
 * 为什么直接喂 `attachStreamsForTest` 的输入流：被测的是分派与入队策略，不是 socket；
 * 真 socket 版本会让这个类起线程、占端口，而测试 JVM 是整轮共用的。
 */
class SessionPendingQueueTest {

    private fun clientWith(frames: List<String>): SessionClient {
        val bytes = frames.fold(ByteArray(0)) { acc, text ->
            acc + Framing.appendFrame(text.toByteArray(Charsets.UTF_8))
        }
        return SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null).also {
            it.attachStreamsForTest(RecordingOutput(), ByteArrayInputStream(bytes))
        }
    }

    @Test
    fun `回显积压超过上限时丢最旧并计数`() {
        val total = 300
        // 载荷要小到 300 条能塞进一次 8KiB 读：否则第一拍只分派一部分，丢的条数就不确定。
        val client = clientWith((0 until total).map { """{"n":$it}""" })
        try {
            val first = client.readEcho()
            assertEquals("超过上限必须丢最旧：第一条应是第 44 条", """{"n":44}""", first)
            assertEquals("丢弃条数必须如实计数", total - 256, client.pendingDropped)
            var count = 1
            var last: String? = first
            while (true) {
                val next = try {
                    client.readEcho()
                } catch (_: java.io.EOFException) {
                    break
                } ?: break
                last = next
                count++
            }
            assertEquals("队列里只留上限条数", 256, count)
            assertEquals("""{"n":299}""", last)
        } finally {
            client.close()
        }
    }

    @Test
    fun `五条服务端推送就地回调，不进 pending`() {
        val pushes = listOf(
            """{"action":"LockState","seq":1,"state":"Unlocked"}""",
            """{"seq":7,"host_recv_us":123456}""",
            """{"state":"Streaming","camera_id":"cam-1"}""",
            """{"state":"Streaming","sample_rate":48000,"channels":1,"kbps":64,"frame_ms":20}""",
            """{"seq":2,"ok":true,"muted":false}""",
        )
        val client = clientWith(pushes)
        val seen = mutableListOf<String>()
        client.onPush = { seen += it }
        try {
            assertNull("推送不许落进回显队列", client.readEcho())
            assertEquals("五条推送必须全部就地回调", pushes, seen)
            assertEquals("就地消费不产生丢弃", 0, client.pendingDropped)
        } finally {
            client.close()
        }
    }

    @Test
    fun `回调未装时推送退回 pending 不丢`() {
        val lockState = """{"action":"LockState","seq":1,"state":"Unlocked"}"""
        val client = clientWith(listOf(lockState))
        try {
            assertEquals("握手期间回调未装，推送必须留在队列里不丢", lockState, client.readEcho())
        } finally {
            client.close()
        }
    }
}
