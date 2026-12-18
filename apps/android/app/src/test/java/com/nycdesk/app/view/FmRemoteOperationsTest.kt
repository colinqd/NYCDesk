package com.nycdesk.app.view

import android.os.Handler
import android.os.Looper
import com.nycdesk.app.net.FileTransport
import com.nycdesk.app.net.FmRemoteOperations
import com.nycdesk.app.protocol.FileOpsMsg
import java.time.Duration
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf

@RunWith(RobolectricTestRunner::class)
class FmRemoteOperationsTest {
    private class RecordingTransport : FileTransport {
        val controls = mutableListOf<String>()
        var accept = true

        override fun sendControl(json: String): Boolean {
            controls += json
            return accept
        }

        override fun sendBulk(json: String): Boolean = true
        override fun inputPending(): Boolean = false
        override fun linkBytesPerSecond(): Long = 0L
    }

    private fun flushMain() {
        shadowOf(Looper.getMainLooper()).idle()
    }

    private fun advanceMain(millis: Long) {
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(millis))
    }

    private fun requestAt(transport: RecordingTransport, index: Int): Map<*, *> =
        com.nycdesk.app.protocol.Json.parse(transport.controls[index]) as Map<*, *>

    private fun statReplyWithCode(path: String, exists: Boolean, code: String): FileOpsMsg.Inbound.Stat =
        FileOpsMsg.Inbound.Stat(
            FileOpsMsg.StatReply(
                ok = true,
                errorCode = "",
                message = "",
                stats = listOf(
                    FileOpsMsg.StatEntry(
                        path = path,
                        exists = exists,
                        isDir = false,
                        size = 0L,
                        mtimeMs = 0L,
                        errorCode = code,
                    ),
                ),
            ),
        )

    private fun statReply(vararg entries: Pair<String, Boolean>): FileOpsMsg.Inbound.Stat =
        FileOpsMsg.Inbound.Stat(
            FileOpsMsg.StatReply(
                ok = true,
                errorCode = "",
                message = "",
                stats = entries.map { (path, exists) ->
                    FileOpsMsg.StatEntry(
                        path = path,
                        exists = exists,
                        isDir = true,
                        size = 0L,
                        mtimeMs = 0L,
                        errorCode = "",
                    )
                },
            ),
        )

    @Test
    fun `远端新建请求发送后等待对应路径应答`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var completed = false
        var failure: String? = null

        operations.makeDirectory("Documents/Reports") {
            completed = true
            failure = it
        }
        assertEquals(1, transport.controls.size)
        val request = requestAt(transport, 0)
        assertEquals("Documents/Reports", request["path"])
        assertEquals(false, request["reply"])
        assertFalse(completed)

        // 路径不匹配的迟到应答不能结束当前操作。
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(
                FileOpsMsg.OpReply("Documents/Other", false, "FILE_EXISTS", "exists"),
            ),
        )
        flushMain()
        assertFalse(completed)

        // 应答说成功只是「宿主认为」，结论要等 file_stat 复核。
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(
                FileOpsMsg.OpReply("Documents/Reports", true, "", ""),
            ),
        )
        flushMain()
        assertFalse("复核回来之前不许把 success 展示成结果", completed)
        assertEquals(2, transport.controls.size)
        assertEquals(listOf("Documents/Reports"), requestAt(transport, 1)["paths"])

        operations.onMessage(statReply("Documents/Reports" to true))
        flushMain()
        assertTrue(completed)
        assertNull(failure)
        operations.cancel()
    }

    @Test
    fun `同时只允许一项远端元数据操作等待应答`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var firstFinished = false
        var secondFailure: String? = null

        operations.delete("old.txt", recursive = false) { firstFinished = true }
        operations.rename("old.txt", "new.txt") { secondFailure = it }
        flushMain()

        assertEquals("只有第一项请求应进入线路", 1, transport.controls.size)
        assertFalse(firstFinished)
        assertTrue(secondFailure.orEmpty().contains("另一项远端文件操作"))
        operations.cancel()
        flushMain()
        assertTrue(firstFinished)
    }

    @Test
    fun `远端取消会结束等待中的操作并移除后续超时回调`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()), timeoutMs = 60_000L)
        var failure: String? = null

        operations.makeDirectory("docs") { failure = it }
        operations.cancel("会话已结束")
        flushMain()

        assertEquals("会话已结束", failure)
        // 取消后即使再收到旧应答也不能二次完成。
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(FileOpsMsg.OpReply("docs", true, "", "")),
        )
        flushMain()
        assertEquals("会话已结束", failure)
    }

    @Test
    fun `超时后旧世代的应答必须被丢弃`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()), timeoutMs = 1_000L)
        var callbacks = 0
        var failure: String? = null

        operations.makeDirectory("docs") {
            callbacks += 1
            failure = it
        }
        advanceMain(1_001L)

        assertEquals("超时必须有一次结果", 1, callbacks)
        assertTrue(failure.orEmpty().contains("超时"))
        assertEquals("超时后要发一次 file_stat 复核", 2, transport.controls.size)

        // 上一世代的应答（同一 kind、同一 path）在这时到达：它不代表任何在途请求。
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(FileOpsMsg.OpReply("docs", true, "", "")),
        )
        flushMain()
        assertEquals("旧世代应答不许再触发回调", 1, callbacks)
        assertEquals(1L, operations.staleReplyDrops)
    }

    @Test
    fun `超时后同目标重试要等复核窗口关闭`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()), timeoutMs = 1_000L)
        var retryFailure: String? = null

        operations.makeDirectory("docs") {}
        advanceMain(1_001L)
        assertEquals(2, transport.controls.size)

        operations.makeDirectory("docs") { retryFailure = it }
        flushMain()
        assertEquals("复核窗口内的同目标重试必须被拒", 2, transport.controls.size)
        assertTrue(retryFailure.orEmpty().contains("超时"))

        // 复核应答关闭窗口：这时同目标重试才允许上线。
        operations.onMessage(statReply("docs" to true))
        flushMain()
        operations.makeDirectory("docs") {}
        flushMain()
        assertEquals(3, transport.controls.size)
        operations.cancel()
    }

    @Test
    fun `复核查不到状态时不许把删除说成成功`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var failure: String? = null
        var completed = false

        operations.delete("old.txt", recursive = false) {
            completed = true
            failure = it
        }
        operations.onMessage(
            FileOpsMsg.Inbound.Delete(FileOpsMsg.OpReply("old.txt", true, "", "")),
        )
        flushMain()
        // exists=false + 权限错误码 = 「查不到」，不是「已经删掉了」。
        operations.onMessage(statReplyWithCode("old.txt", false, "FILE_ACCESS_DENIED"))
        flushMain()

        assertTrue(completed)
        assertTrue(failure.orEmpty().contains("查不到"))
    }

    @Test
    fun `纯大小写改名不会被复核成仍然存在`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var failure: String? = "unexpected"

        operations.rename("docs/Readme.txt", "README.txt") { failure = it }
        operations.onMessage(
            FileOpsMsg.Inbound.Rename(
                FileOpsMsg.OpReply("docs/Readme.txt", true, "", "", newPath = "docs/README.txt"),
            ),
        )
        flushMain()
        // 大小写不敏感的宿主上用源路径 stat 命中的就是改名后的条目：
        // 复核必须只问目标，不能要求「源消失」。
        assertEquals(listOf("docs/README.txt"), requestAt(transport, 1)["paths"])

        operations.onMessage(statReply("docs/README.txt" to true))
        flushMain()
        assertNull(failure)
    }

    @Test
    fun `跨 kind 的旧世代应答不能冒充本次请求`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()), timeoutMs = 1_000L)
        var mkdirCalls = 0

        operations.delete("x", recursive = false) {}
        advanceMain(1_001L)
        assertEquals("超时后要发一次复核", 2, transport.controls.size)

        // DELETE 超时后改 MKDIR 同一个目标：旧 stat 应答按路径就能冒充本次复核，
        // 所以闸不能看 kind，只按目标相交拒绝。
        var rejection: String? = null
        operations.makeDirectory("x") {
            mkdirCalls += 1
            rejection = it
        }
        flushMain()
        assertEquals(2, transport.controls.size)
        assertTrue(rejection.orEmpty().contains("超时"))

        operations.onMessage(statReply("x" to true))
        flushMain()
        assertEquals("被拒的那次操作不许被回调", 1, mkdirCalls)

        operations.makeDirectory("x") {}
        flushMain()
        assertEquals("窗口关闭后同目标才允许上线", 3, transport.controls.size)
        operations.cancel()
    }

    @Test
    fun `复核途中取消只回调一次`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var callbacks = 0
        var failure: String? = null

        operations.makeDirectory("docs") {
            callbacks += 1
            failure = it
        }
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(FileOpsMsg.OpReply("docs", true, "", "")),
        )
        flushMain()
        operations.cancel("会话已结束")
        flushMain()
        // 复核应答在那之后到达：取消已经交付过结果，它不许再交付第二次。
        operations.onMessage(statReply("docs" to true))
        flushMain()

        assertEquals(1, callbacks)
        assertEquals("会话已结束", failure)
    }

    @Test
    fun `应答成功但复核不一致时不显示成功`() {
        val transport = RecordingTransport()
        val operations = FmRemoteOperations(transport, Handler(Looper.getMainLooper()))
        var failure: String? = null
        var completed = false

        operations.makeDirectory("docs") {
            completed = true
            failure = it
        }
        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(FileOpsMsg.OpReply("docs", true, "", "")),
        )
        flushMain()
        operations.onMessage(statReply("docs" to false))
        flushMain()

        assertTrue(completed)
        assertTrue(failure.orEmpty().contains("复核"))
        assertTrue(failure.orEmpty().contains("不存在"))
    }
}
