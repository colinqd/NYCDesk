package com.nycdesk.app.net.host

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** 协议输入帧 → 注入端调用：单位、按钮编号、位置记忆与 seq 去重。 */
class HostInputTest {

    private fun json(text: String): ByteArray = text.toByteArray(Charsets.UTF_8)

    @Test
    fun `MouseMove 归一坐标按 0 到 1 交给注入端`() {
        val event = HostInput.parse(
            json("""{"kind":"MouseMove","seq":1,"x_norm":5000,"y_norm":2500,"dx":0,"dy":0}"""),
        ) as HostInput.Event.Pointer
        assertEquals(HostInput.ACTION_MOVE, event.action)
        assertEquals(0.5f, event.x, 0.0001f)
        assertEquals(0.25f, event.y, 0.0001f)
        assertEquals(HostInput.BUTTON_NONE, event.button)
    }

    @Test
    fun `MouseButton 的 wire 名映射到固定按钮编号`() {
        fun button(name: String): Int = (HostInput.parse(
            json("""{"kind":"MouseButton","seq":2,"button":"$name","down":true}"""),
        ) as HostInput.Event.Pointer).button

        assertEquals(HostInput.BUTTON_LEFT, button("Left"))
        assertEquals(HostInput.BUTTON_RIGHT, button("Right"))
        assertEquals(HostInput.BUTTON_MIDDLE, button("Middle"))
        assertEquals(HostInput.BUTTON_X1, button("X1"))
        assertEquals(HostInput.BUTTON_X2, button("X2"))
        assertEquals(HostInput.BUTTON_NONE, button("None"))

        val down = HostInput.parse(
            json("""{"kind":"MouseButton","seq":3,"button":"Left","down":true}"""),
        ) as HostInput.Event.Pointer
        val up = HostInput.parse(
            json("""{"kind":"MouseButton","seq":4,"button":"Left","down":false}"""),
        ) as HostInput.Event.Pointer
        assertEquals(HostInput.ACTION_DOWN, down.action)
        assertEquals(HostInput.ACTION_UP, up.action)
    }

    @Test
    fun `滚轮两轴分开传且符号不变`() {
        val vertical = HostInput.parse(
            json("""{"kind":"MouseWheel","seq":5,"wheel":-120,"hwheel":0}"""),
        ) as HostInput.Event.Wheel
        assertEquals(0, vertical.deltaX)
        assertEquals(-120, vertical.deltaY)

        val horizontal = HostInput.parse(
            json("""{"kind":"MouseWheel","seq":6,"wheel":0,"hwheel":120}"""),
        ) as HostInput.Event.Wheel
        assertEquals(120, horizontal.deltaX)
        assertEquals(0, horizontal.deltaY)
    }

    @Test
    fun `按键与文本走不同 action`() {
        val keyDown = HostInput.parse(
            json("""{"kind":"Key","seq":7,"scan_code":30,"down":true}"""),
        ) as HostInput.Event.Key
        assertEquals(HostInput.KEY_DOWN, keyDown.action)
        assertEquals(30, keyDown.keysym)
        assertNull(keyDown.text)

        val keyUp = HostInput.parse(
            json("""{"kind":"Key","seq":8,"scan_code":30,"down":false}"""),
        ) as HostInput.Event.Key
        assertEquals(HostInput.KEY_UP, keyUp.action)

        // 线上 text 消息没有 kind（裸 JSON 只有 text+seq）；带一个不认识的 kind 必须被忽略。
        val unknownKind = HostInput.parse(
            json("""{"kind":"Text","seq":1,"text":"你好","replace_len":0}"""),
        )
        assertEquals(HostInput.Event.Ignore, unknownKind)
    }

    @Test
    fun `session_text 的裸 JSON 被识别为文本注入`() {
        val text = HostInput.parse(json("""{"text":"你好","seq":3,"replace_len":0}""")) as HostInput.Event.Key
        assertEquals(HostInput.KEY_TEXT, text.action)
        assertEquals("你好", text.text)
        assertEquals(0, text.keysym)
    }

    @Test
    fun `ReleaseAll 与 keyframe_request 不会互相误判`() {
        val release = HostInput.parse(json("""{"kind":"ReleaseAll","seq":9}"""))
        assertEquals(HostInput.Event.ReleaseAll, release)

        // keyframe_request 带 reason，但它不是输入；解析层必须返回 Ignore，
        // 否则会话层会把它当 BYE（协议里 bye 的判据就是"有 code 或 reason"）。
        val keyframe = HostInput.parse(
            json("""{"reason":"Recovery","frame_id":12,"stream_id":0}"""),
        )
        assertEquals(HostInput.Event.Ignore, keyframe)
    }

    @Test
    fun `按钮与滚轮沿用最后一次绝对位置`() {
        val sink = RecordingInputSink()
        val dispatcher = HostInputDispatcher(sink)

        dispatcher.dispatch(
            HostInput.Event.Pointer(HostInput.ACTION_MOVE, 0.25f, 0.75f, HostInput.BUTTON_NONE, 0f, 0f),
            seq = 1,
        )
        dispatcher.dispatch(
            HostInput.Event.Pointer(HostInput.ACTION_DOWN, -1f, -1f, HostInput.BUTTON_LEFT, 0f, 0f),
            seq = 2,
        )

        assertEquals(2, sink.pointers.size)
        val pressed = sink.pointers.last()
        assertEquals("按下事件必须带上一条 MouseMove 的位置", 0.25f, pressed.x, 0.0001f)
        assertEquals(0.75f, pressed.y, 0.0001f)
        assertEquals(HostInput.BUTTON_LEFT, pressed.button)
        assertEquals(HostInput.ACTION_DOWN, pressed.action)
    }

    @Test
    fun `过期或重复的 seq 被丢弃且不落到注入端`() {
        val sink = RecordingInputSink()
        val dispatcher = HostInputDispatcher(sink)
        val event = HostInput.Event.Key(HostInput.KEY_DOWN, 30, null)

        assertTrue(dispatcher.dispatch(event, seq = 5))
        assertFalse("重复 seq 必须丢", dispatcher.dispatch(event, seq = 5))
        assertFalse("过期 seq 必须丢", dispatcher.dispatch(event, seq = 4))
        assertTrue(dispatcher.dispatch(event, seq = 6))

        assertEquals(2, sink.keys.size)
        assertEquals(2, dispatcher.droppedStale)
    }

    @Test
    fun `文本与输入各自独立编号，互不判为过期`() {
        val sink = RecordingInputSink()
        val dispatcher = HostInputDispatcher(sink)
        assertTrue(dispatcher.dispatch(HostInput.Event.Key(HostInput.KEY_DOWN, 30, null), seq = 50))
        assertTrue(
            "输入已经到 seq 50 时，第一条 text 的 seq=1 不是过期（协议里两条序号线独立）",
            dispatcher.dispatch(HostInput.Event.Key(HostInput.KEY_TEXT, 0, "你好"), seq = 1),
        )
        assertFalse(dispatcher.dispatch(HostInput.Event.Key(HostInput.KEY_TEXT, 0, "你"), seq = 1))
        assertTrue(dispatcher.dispatch(HostInput.Event.Key(HostInput.KEY_UP, 30, null), seq = 51))
    }

    @Test
    fun `未知帧与空文本不会调到注入端`() {
        val sink = RecordingInputSink()
        val dispatcher = HostInputDispatcher(sink)
        assertFalse(dispatcher.dispatch(HostInput.Event.Ignore))
        assertFalse(dispatcher.dispatch(HostInput.parse(json("""{"text":"","seq":1}"""))))
        assertEquals(0, sink.keys.size)
    }
}
