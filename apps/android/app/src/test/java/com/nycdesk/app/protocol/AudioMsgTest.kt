package com.nycdesk.app.protocol

import org.junit.Assert.*
import org.junit.Test

/**
 * 麦克风族的线上口径（schema_rev 24，NYCD-154）。
 *
 * 这一份守的是「卡片与实现错在同一个假设上就会永远绿」（CREW 2026-11-26）的反面：
 * 每条断言都直接落到**线上字节**，而不是"构造完再解回来自己"。
 * 最关键的一条是 denied/无设备时的 audio_state：它**没有 audio_id 键**（生成器省略空串），
 * 判别只能靠 sample_rate —— 这一条是 native 侧实测踩出来的（用 audio_id 判会让
 * 「对方没允许开麦克风」在线上消失）。
 */
class AudioMsgTest {

    @Test
    fun `audio_start 带 kbps 且没有 width height`() {
        val json = AudioMsg.start("mic-a", 64)
        val root = Json.parse(json) as Map<*, *>
        assertEquals("mic-a", root["audio_id"])
        assertEquals(64L, root["kbps"])
        // 被控端按「有 kbps、没有 width/height」认出 audio_start：多写一个 width 就会被判成
        // camera_start（判据见 native protocol_dispatch.hpp）。
        assertFalse(root.containsKey("width"))
        assertFalse(root.containsKey("height"))
    }

    @Test
    fun `audio_stop 的原因字段叫 detail 不叫 reason`() {
        val json = AudioMsg.stop("mic-a", "client_toggle_off")
        val root = Json.parse(json) as Map<*, *>
        assertEquals("mic-a", root["audio_id"])
        assertEquals("client_toggle_off", root["detail"])
        // 叫 reason 的停流消息会被对端当成 BYE（判据是"有 code 或 reason"），整个会话被关掉。
        assertFalse(root.containsKey("reason"))
        assertFalse(root.containsKey("code"))
        assertFalse(root.containsKey("kbps"))
    }

    @Test
    fun `audio_list 解析出设备与 allowed`() {
        val list = AudioMsg.parseList(
            """{"allowed":true,"devices":[{"audio_id":"mic-a","name":"麦克风 (USB)","is_default":true},{"audio_id":"mic-b"}]}""",
        )
        assertNotNull(list)
        assertTrue(list!!.allowed)
        assertEquals(2, list.devices.size)
        assertEquals("mic-a", list.devices[0].audioId)
        assertEquals("麦克风 (USB)", list.devices[0].name)
        assertTrue(list.devices[0].isDefault)
        assertFalse(list.devices[1].isDefault)
    }

    @Test
    fun `audio_list 在未授权时是 allowed=false 且空表`() {
        val list = AudioMsg.parseList("""{"allowed":false,"devices":[]}""")
        assertNotNull(list)
        assertFalse(list!!.allowed)
        assertTrue(list.devices.isEmpty())
    }

    @Test
    fun `audio_state 构造器恒写出四个数值字段，denied 不带 audio_id`() {
        val denied = Json.parse(
            AudioMsg.state(AudioMsg.STATE_DENIED, errorCode = AudioMsg.ERROR_DENIED, message = "m"),
        ) as Map<*, *>
        assertEquals("Denied", denied["state"])
        assertFalse("空串字段必须省略（audio_id 不是判别键）", denied.containsKey("audio_id"))
        assertEquals(48000L, denied["sample_rate"])
        assertEquals(1L, denied["channels"])
        assertEquals(128L, denied["kbps"])
        assertEquals(21L, denied["frame_ms"])
        assertFalse("不许带 camera_state 的 width/height", denied.containsKey("width"))
        assertNotNull("产出必须被自家判别器认出（与 native 同判据）", AudioMsg.parseState(Json.stringify(denied)))

        val stopped = Json.parse(AudioMsg.state(AudioMsg.STATE_STOPPED, audioId = "default")) as Map<*, *>
        assertEquals("Stopped", stopped["state"])
        assertEquals("default", stopped["audio_id"])
        assertEquals(48000L, stopped["sample_rate"])
        assertEquals(21L, stopped["frame_ms"])
        assertFalse("空 error_code/message 不许写出", stopped.containsKey("error_code"))
        assertFalse("空 message 不许写出", stopped.containsKey("message"))
    }

    @Test
    fun `audio_state 的判别键是 sample_rate，denied 没有 audio_id 也能认`() {
        val state = AudioMsg.parseState(
            """{"state":"Denied","error_code":"AUDIO_DENIED","message":"microphone is not allowed on this host (start with --allow-audio)","sample_rate":48000,"channels":1,"kbps":64,"frame_ms":21}""",
        )
        assertNotNull("denied 状态必须能被认出来（没有 audio_id 键）", state)
        assertTrue(state!!.denied)
        assertEquals(AudioMsg.ERROR_DENIED, state.errorCode)
        assertEquals(48000, state.sampleRate)
        assertEquals(21, state.frameMs)
        assertTrue(state.asc.isEmpty())
        // 同一份 JSON 不许被当成列表（两条推送各有各的消费者）。
        assertNull(AudioMsg.parseList("""{"state":"Denied","sample_rate":48000}"""))
    }

    @Test
    fun `audio_state streaming 带 ASC，解码出来是 AAC-LC 单声道`() {
        // 0x11 0x88 = AAC-LC / 48 kHz / 单声道（与 AVTransportConfig 的标准写法一致）
        val state = AudioMsg.parseState(
            """{"state":"Streaming","audio_id":"mic-a","sample_rate":48000,"channels":1,"kbps":64,"frame_ms":21,"asc":"EYg="}""",
        )
        assertNotNull(state)
        assertTrue(state!!.streaming)
        assertEquals("mic-a", state.audioId)
        assertArrayEquals(byteArrayOf(0x11, 0x88.toByte()), state.asc)
        assertEquals(1, state.channels)
    }

    @Test
    fun `audio_state 不认摄像头状态与锁状态`() {
        // camera_state：有 state、没有 sample_rate —— 不许被当成音频。
        assertNull(
            AudioMsg.parseState(
                """{"state":"Denied","camera_id":"cam-a","width":640,"height":480,"fps":15,"kbps":800}""",
            ),
        )
        // lock_state：state=Locked，同样没有 sample_rate。
        assertNull(AudioMsg.parseState("""{"action":"LockState","seq":1,"state":"Locked"}"""))
        // 输入回显也不是。
        assertNull(AudioMsg.parseState("""{"kind":"MouseMove","seq":3,"x_norm":100}"""))
    }
}
