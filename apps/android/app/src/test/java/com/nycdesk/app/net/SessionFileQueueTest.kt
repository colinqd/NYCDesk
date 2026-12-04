package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.OutputStream
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/**
 * 文件通道对**写队列**的要求（NYCD-141 的核心约束：传大文件不许拖累视频与输入）。
 *
 * 三条不能退让的规则，各有一条用例：
 *   1. 文件块**绝不挤掉**任何待发的帧（尤其输入帧）；
 *   2. 文件块仍然只由唯一的写线程写 socket（NYCD-100：主线程写 socket 直接闪退）；
 *   3. 入站的文件族消息**不进 `pending`**，走读线程回调 —— 否则一次 100 MB 的传输会
 *      往一个没人取的队列里塞几千条消息。
 */
class SessionFileQueueTest {

    private fun clientWith(out: OutputStream, input: java.io.InputStream? = null): SessionClient =
        SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null).also {
            it.attachStreamsForTest(out, input)
        }

    private fun fileChunk(n: Int): String =
        FileMsg.chunk("t-$n", n.toLong() * 1024L, ByteArray(1024) { it.toByte() })

    private fun inputText(n: Int): String = """{"text":"m$n","seq":$n}"""

    @Test
    fun `文件块洪水不挤掉一条输入帧`() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        try {
            client.sendText("first")
            assertTrue("写线程必须先真的卡在 write 上", out.firstWriteStarted.await(5, TimeUnit.SECONDS))
            val inputs = 100
            repeat(inputs) { client.sendText("m$it") }
            val queuedBefore = client.queuedFrames
            var refused = 0
            repeat(400) { if (!client.queueFileFrame(fileChunk(it))) refused++ }

            assertEquals("文件块一条输入都不许挤掉", 0, client.droppedInputFrames)
            assertTrue("队列满了文件块必须被拒收（由发送端下一拍重试）", refused > 0)
            assertTrue("队列容量不许被文件块冲破", client.queuedFrames <= queuedBefore + 400)

            out.releaseFirstWrite.countDown()
            waitUntil("写线程把队列排空") { client.queuedFrames == 0 }
            // 第一条（first）在写线程卡住之前就已经落盘，所以这里按编号数，不按条数数。
            val sentInputs = out.payloads.count { Regex("\"text\":\"m[0-9]+\"").containsMatchIn(it) }
            assertEquals("100 条输入必须全部发出去", inputs, sentInputs)
            assertTrue("文件块也必须发出去一部分：${out.payloads.size}", out.payloads.size > inputs)
        } finally {
            client.close()
        }
    }

    @Test
    fun `文件块由写线程写 socket，主线程一次都不碰`() {
        val out = RecordingOutput()
        val client = clientWith(out)
        try {
            val main = thread(name = "main") {
                repeat(4) { client.queueFileFrame(fileChunk(it)) }
            }
            main.join(5_000)
            assertFalse("入队必须立刻返回，不许在调用线程上写 socket", main.isAlive)
            waitUntil("四条文件帧都写完") { out.payloads.size == 4 }
            assertEquals(
                listOf(
                    "nycdesk-p2p-writer",
                    "nycdesk-p2p-writer",
                    "nycdesk-p2p-writer",
                    "nycdesk-p2p-writer",
                ),
                out.writeThreads.toList(),
            )
        } finally {
            client.close()
        }
    }

    @Test
    fun `入站 file_accept 走回调，不进 pending`() {
        val accept = FileMsg.accept("t-1", 4096, 8192)
        val framed = Framing.appendFrame(accept.toByteArray(Charsets.UTF_8))
        val client = clientWith(RecordingOutput(), ByteArrayInputStream(framed))
        try {
            var received: FileInbound? = null
            client.onFileMessage = { received = it }
            val echo = client.readEcho()
            assertNotNull("文件族消息不许落进待取队列", received)
            val got = received as FileInbound.Accept
            assertEquals("t-1", got.transferId)
            assertEquals(4096L, got.resumeFrom)
            assertEquals(8192L, got.windowBytes)
            assertEquals("readEcho 不该把这条当回包返回", null, echo)
        } finally {
            client.close()
        }
    }

    @Test
    fun `没有输入待发时 inputFramesPending 为假`() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        try {
            assertFalse("空队列时文件不该让路", client.inputFramesPending)
            client.sendText("first")
            assertTrue(out.firstWriteStarted.await(5, TimeUnit.SECONDS))
            client.sendText("queued")
            assertTrue("有输入排队时文件块必须让路", client.inputFramesPending)
            out.releaseFirstWrite.countDown()
            waitUntil("写线程把队列排空") { client.queuedFrames == 0 }
            assertFalse(client.inputFramesPending)
        } finally {
            client.close()
        }
    }
}
