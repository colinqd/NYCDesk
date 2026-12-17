package com.nycdesk.app.view

import android.os.Handler
import android.os.Looper
import com.nycdesk.app.net.FileTransport
import com.nycdesk.app.net.FmRemoteOperations
import com.nycdesk.app.protocol.FileOpsMsg
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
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
        val request = com.nycdesk.app.protocol.Json.parse(transport.controls.single()) as Map<*, *>
        assertEquals("Documents/Reports", request["path"])
        assertEquals(false, request["reply"])
        assertFalse(completed)

        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(
                FileOpsMsg.OpReply("Documents/Other", false, "FILE_EXISTS", "exists"),
            ),
        )
        flushMain()
        assertFalse("不匹配路径的迟到应答不能结束当前操作", completed)

        operations.onMessage(
            FileOpsMsg.Inbound.Mkdir(
                FileOpsMsg.OpReply("Documents/Reports", true, "", ""),
            ),
        )
        flushMain()
        assertTrue(completed)
        assertEquals(null, failure)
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
}
