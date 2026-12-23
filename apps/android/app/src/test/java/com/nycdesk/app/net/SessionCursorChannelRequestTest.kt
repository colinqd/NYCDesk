package com.nycdesk.app.net

import com.nycdesk.app.protocol.CursorMsg
import com.nycdesk.app.protocol.Json
import org.junit.Assert.*
import org.junit.Test

/**
 * 光标通道声明（NYCD-344 观察 1）：`startVideoDecoder` 里那条 `requestCursorChannel()`
 * 在线上必须是 `session.cursor_shape_request{shape_id=0}` —— 宿主只认 shape_id=0 为
 * 「我支持光标通道」的协商信号，收不到就不激活通道、手机永远没有 `cursor_rx`。
 */
class SessionCursorChannelRequestTest {
    @Test
    fun `声明光标通道发的是 shape_id=0 的 cursor_shape_request`() {
        withRecordingClient { client, out ->
            client.requestCursorChannel()
            waitUntil("cursor_shape_request 落到写线程上") { out.payloads.isNotEmpty() }
            val body = Json.parse(out.payloads[0]) as Map<*, *>
            assertTrue("必须是 shape_id=0 的协商声明：${out.payloads[0]}", CursorMsg.isShapeRequest(body))
            assertEquals(0L, (body["shape_id"] as Number).toLong())
        }
    }
}
