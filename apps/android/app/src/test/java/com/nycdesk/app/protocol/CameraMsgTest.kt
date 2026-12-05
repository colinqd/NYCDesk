package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头控制消息的**线口径**（schema_rev 21 的 `session.camera_start` / `camera_stop` / `camera_state`）。
 *
 * 为什么值得一条用例：会话消息线上是**裸 JSON、没有 id**，收发两端只能按「有哪些键」认同一条消息。
 * 于是这里断言的正是宿主的判别条件（`protocol_dispatch.hpp:IsCameraStartJson` / `IsCameraStopJson`）：
 *   * start：有 width + height，且没有 session_id / role / profile / left / top；
 *   * stop ：有 camera_id，且没有 width / height，也**不能有 reason**（带 reason 的会被当 BYE，
 *     一关摄像头会话就断了）；
 *   * state：`state` 的取值落在 CameraStreamState 的 wire 名里，且与 lock_state 的
 *     Locked/Unlocked 不相交。
 *
 * 这些键少一个/多一个都不是「格式不好看」：对端会把它当成别的消息，而两边日志都很正常。
 */
class CameraMsgTest {

    @Test
    fun `camera_start 的键结构与宿主的判据一致`() {
        val text = Msg.cameraStart("", 640, 480, 15, 800)
        val body = Json.parse(text) as Map<*, *>
        assertTrue("必须带 width（宿主据此认这条消息）", body.containsKey("width"))
        assertTrue("必须带 height", body.containsKey("height"))
        for (forbidden in listOf("session_id", "role", "profile", "left", "top", "action")) {
            assertFalse("$forbidden 会让这条被当成别的消息（START / viewport）", body.containsKey(forbidden))
        }
        assertEquals(640, (body["width"] as Number).toInt())
        assertEquals(480, (body["height"] as Number).toInt())
        assertEquals(15, (body["fps"] as Number).toInt())
        assertEquals(800, (body["kbps"] as Number).toInt())
        assertFalse("空 camera_id = 任选第一台：生成器对空串会省略该键，这里也必须省", body.containsKey("camera_id"))
    }

    @Test
    fun `指定了 camera_id 才写它——它不是判据键，不能靠它认消息`() {
        val body = Json.parse(Msg.cameraStart("cam-1", 640, 480, 15, 800)) as Map<*, *>
        assertEquals("cam-1", body["camera_id"])
        assertTrue("仍然要有 width/height：判别键不变", body.containsKey("width") && body.containsKey("height"))
    }

    @Test
    fun `camera_stop 带 camera_id 且没有 width-height-reason`() {
        val text = Msg.cameraStop("cam-1", "user_closed")
        val body = Json.parse(text) as Map<*, *>
        assertEquals("cam-1", body["camera_id"])
        assertFalse("带 width/height 会变成 camera_start", body.containsKey("width") || body.containsKey("height"))
        assertFalse("带 reason 会被当成 BYE：一关摄像头会话就断了", body.containsKey("reason"))
        assertEquals("原因字段必须叫 detail", "user_closed", body["detail"])
    }

    @Test
    fun `camera_state 按 state 的取值认，不与 lock_state 混`() {
        val inbound = RemoteControlInbound.parse("""{"state":"Streaming","camera_id":"cam-1","fps":15}""")
        val camera = inbound as RemoteControlInbound.CameraState
        assertEquals("Streaming", camera.state)
        assertEquals("cam-1", camera.cameraId)

        val denied = RemoteControlInbound.parse(
            """{"state":"Denied","error_code":"CAMERA_DENIED","message":"not allowed"}""",
        ) as RemoteControlInbound.CameraState
        assertEquals("CAMERA_DENIED", denied.errorCode)

        // 反向证据：锁状态仍走它自己那一支，不许被这条吃掉。
        val lock = RemoteControlInbound.parse("""{"action":"LockState","seq":3,"state":"Locked"}""")
        assertTrue("lock_state 必须仍然解析成 LockState", lock is RemoteControlInbound.LockState)

        // 未知 state 取值不当状态处理：宁可当无关帧，也不许猜成「开着」。
        assertEquals(null, RemoteControlInbound.parse("""{"state":"Someday"}"""))
    }
}
