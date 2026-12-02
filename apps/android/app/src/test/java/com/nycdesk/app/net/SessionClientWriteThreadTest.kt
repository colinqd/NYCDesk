package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.IOException
import java.io.OutputStream
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/**
 * 写路径的线程纪律（2026-12-02 真机 P0：显示远程桌面后一秒内闪退）。
 *
 * 现场 logcat 是 `NetworkOnMainThreadException`，栈顶 `SessionClient.writeFrame`，
 * 触发者是主线程 Handler 排下来的 `MainActivity.emitViewport()`。所以这里的断言不是
 * "某条消息发对了"，而是**"socket 的写到底发生在哪条线程上"**——那正是崩溃的判据，
 * 也是挪一个调用点治不好的那部分。
 *
 * 为什么要一条假输出流而不是真 socket：真 socket 的 `OutputStream` 只在调用线程里执行
 * `write`，服务端看不到写线程；只有换成可记录线程的假流，"写入线程是谁"才是个可断言的事实。
 */
class SessionClientWriteThreadTest {

    /**
     * 假输出流：记录每条帧**由哪条线程写进来**，可选在第一条帧上卡住以制造满队列。
     *
     * 卡住必须是"写线程卡在 write 里"——这正是真实场景（对端零窗口 / 链路半死）里
     * 队列被顶满的方式，只有这样才能验证队列满时的策略，而不是验证一个假想的满队列。
     */
    private class RecordingOutput(private val blockFirstWrite: Boolean = false) : OutputStream() {
        val writeThreads: MutableList<String> = Collections.synchronizedList(mutableListOf())
        val payloads: MutableList<String> = Collections.synchronizedList(mutableListOf())
        val firstWriteStarted = CountDownLatch(1)
        val releaseFirstWrite = CountDownLatch(1)

        override fun write(b: Int) = throw UnsupportedOperationException("帧必须整条写")

        override fun write(b: ByteArray, off: Int, len: Int) {
            val length = Framing.readLength(b.copyOfRange(off, off + Framing.HEADER_BYTES)).toInt()
            writeThreads += Thread.currentThread().name
            payloads += String(b, off + Framing.HEADER_BYTES, length, Charsets.UTF_8)
            if (blockFirstWrite && firstWriteStarted.count > 0L) {
                firstWriteStarted.countDown()
                releaseFirstWrite.await(5, TimeUnit.SECONDS)
            }
        }
    }

    /** 不连 socket 的会话：只把输出流挂成假流，写线程在第一次入队时自己起来。 */
    private fun clientWith(out: OutputStream): SessionClient =
        SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null).also {
            it.attachStreamsForTest(out)
        }

    private fun waitUntil(what: String, timeoutMs: Long = 5_000, condition: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            if (condition()) return
            Thread.sleep(10)
        }
        fail("等待超时（${timeoutMs}ms）：$what")
    }

    /** 从帧载荷里取出文本帧的正文，用来辨认"哪一条输入活下来了"。 */
    private fun textOf(payload: String): String? =
        Regex("\"text\":\"(m\\d+)\"").find(payload)?.groupValues?.get(1)

    @Test
    fun sendViewportFromMainThread_neverWritesOnTheCallingThread() {
        val out = RecordingOutput()
        val client = clientWith(out)
        try {
            // 崩溃现场就是这条线程：主线程的 Handler 回调直接调 sendViewport。
            val main = thread(name = "main") {
                client.sendViewport(0, 0, 10_000, 10_000, 1080, 1920, 1.0)
            }
            main.join(5_000)
            assertFalse("sendViewport 必须立刻返回，不许在调用线程上写 socket", main.isAlive)
            waitUntil("viewport 帧落到写线程上") { out.payloads.isNotEmpty() }
            assertEquals(
                "所有写入都必须落在唯一的写线程上",
                listOf("nycdesk-p2p-writer"),
                out.writeThreads.toList(),
            )
            assertFalse("主线程不许出现在写入线程里", out.writeThreads.contains("main"))
            assertTrue("帧内容要是 session.viewport", out.payloads[0].contains("\"left\":"))
        } finally {
            client.close()
        }
    }

    @Test
    fun inputFramesFromAnyThreadAlsoLandOnTheWriterThread() {
        val out = RecordingOutput()
        val client = clientWith(out)
        try {
            // 手势/滚轮/按键都可能从 UI 线程直接触发，所以输入帧走同一条队列。
            val main = thread(name = "main") {
                client.sendText("m0")
                client.sendRelease()
            }
            main.join(5_000)
            waitUntil("两条输入帧都写完") { out.payloads.size == 2 }
            assertEquals(listOf("nycdesk-p2p-writer", "nycdesk-p2p-writer"), out.writeThreads.toList())
        } finally {
            client.close()
        }
    }

    @Test
    fun fullQueueDropsOldestInputAndNeverBlocksTheCaller() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        try {
            // 第一条被写线程取走并卡在 write 里 —— 此后队列只能靠"丢最旧"吸收。
            client.sendText("first")
            assertTrue("写线程必须先真的卡在 write 上", out.firstWriteStarted.await(5, TimeUnit.SECONDS))
            val flooded = thread(name = "ui") {
                for (i in 1..400) client.sendText("m$i")
            }
            flooded.join(5_000)
            assertFalse("队列满时输入帧入队不许阻塞 UI 线程", flooded.isAlive)
            assertEquals(
                "灌进去的每一条要么还在队列里、要么被记成丢弃，不许凭空消失",
                400,
                client.queuedFrames + client.droppedInputFrames,
            )
            assertTrue("队列容量远小于 400，必须真的丢过", client.droppedInputFrames > 0)

            out.releaseFirstWrite.countDown()
            waitUntil("写线程把队列排空") { client.queuedFrames == 0 }
            val kept = out.payloads.mapNotNull { textOf(it) }
            assertFalse("最旧的输入必须被丢掉（过期即无用）", kept.contains("m1"))
            assertTrue("最新的输入必须还在", kept.contains("m400"))
        } finally {
            client.close()
        }
    }

    @Test
    fun controlFrameIsNeverDroppedEvenWhenTheQueueIsFull() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        try {
            client.sendText("first")
            assertTrue(out.firstWriteStarted.await(5, TimeUnit.SECONDS))
            for (i in 1..400) client.sendText("m$i")
            val droppedBefore = client.droppedInputFrames
            // 队列此刻是满的：控制帧必须挤掉一条过期输入挤进来，而不是被丢掉。
            client.sendViewport(0, 0, 10_000, 10_000, 1080, 1920, 1.0)
            assertEquals("控制帧腾位的方式是挤掉一条输入", droppedBefore + 1, client.droppedInputFrames)

            out.releaseFirstWrite.countDown()
            waitUntil("写线程把队列排空") { client.queuedFrames == 0 }
            assertTrue(
                "viewport 这种控制帧丢了就是「画面按旧裁剪发」，必须真的送到",
                out.payloads.any { it.contains("\"left\":") },
            )
        } finally {
            client.close()
        }
    }

    @Test
    fun controlEnqueueFailsInsteadOfHangingWhenTheQueueIsAllControlFrames() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        client.controlEnqueueTimeoutMs = 50
        try {
            client.requestKeyframe()
            assertTrue(out.firstWriteStarted.await(5, TimeUnit.SECONDS))
            // 队列里全是控制帧 = 写线程真卡在 socket 上；控制帧不许丢，只能等，等不到就报错。
            var congested: IOException? = null
            for (i in 1..400) {
                try {
                    client.requestKeyframe()
                } catch (e: IOException) {
                    congested = e
                    break
                }
            }
            assertNotNull("队列全是控制帧时必须报错，不许静默丢弃或无限等待", congested)
            assertTrue(
                "错误必须点名「写队列拥塞」，让人一眼看出是通道卡住而不是配置错：${congested!!.message}",
                congested.message!!.contains("写队列拥塞"),
            )
        } finally {
            out.releaseFirstWrite.countDown()
            client.close()
        }
    }

    @Test
    fun writeFailureIsReportedToProducersInsteadOfBlockingForever() {
        val failing = object : OutputStream() {
            override fun write(b: Int) = throw IOException("boom")
            override fun write(b: ByteArray, off: Int, len: Int) = throw IOException("boom")
        }
        val client = clientWith(failing)
        try {
            client.sendText("m0")
            // 写线程已经死了：之后的发送必须立刻拿到 IOException，而不是排进一个没人收的队列。
            waitUntil("写失败传播到调用方") {
                try {
                    client.sendText("m1")
                    false
                } catch (e: IOException) {
                    e.message!!.contains("已断开")
                }
            }
        } finally {
            client.close()
        }
    }

    @Test
    fun closeStopsTheWriterThreadAndRejectsFurtherSends() {
        val out = RecordingOutput(blockFirstWrite = true)
        val client = clientWith(out)
        client.sendText("m0")
        assertTrue(out.firstWriteStarted.await(5, TimeUnit.SECONDS))
        val writer = client.writerThreadRef
        assertNotNull(writer)
        client.close()
        out.releaseFirstWrite.countDown()
        writer!!.join(2_000)
        assertFalse("close 之后写线程必须退出，不许泄漏", writer.isAlive)
        try {
            client.sendText("m1")
            fail("关闭后的会话不许再接受发送")
        } catch (e: IOException) {
            assertTrue("错误要说明是会话已关闭：${e.message}", e.message!!.contains("已关闭"))
        }
    }
}
