package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 注入决策层：手势合并、抬手清场、无障碍不可用时的拒绝路径、按键/滚轮翻译。
 *
 * 夹具只从这里给的事实出发：归一坐标 0..10000 是协议量（见 [ScreenGeometry] 的注释），
 * 像素断言用「当前方向尺寸」算，不另抄一份屏幕参数。
 */
class InjectionEngineTest {

    private class FakeClock(var now: Long = 1_000L) {
        fun read(): Long = now
        fun advance(ms: Long) { now += ms }
    }

    private data class Stroke(val points: List<ScreenGeometry.PointPx>, val durationMs: Long)

    private class RecordingOutput : InjectionEngine.Output {
        val strokes = mutableListOf<Stroke>()
        val texts = mutableListOf<String>()
        val globalActions = mutableListOf<Int>()
        var deletes = 0
        var releases = 0
        var accept = true

        override fun stroke(points: List<ScreenGeometry.PointPx>, durationMs: Long): Boolean {
            if (accept) strokes += Stroke(points, durationMs)
            return accept
        }

        override fun appendText(text: String): Boolean {
            if (accept) texts += text
            return accept
        }

        override fun deleteBackward(): Boolean {
            if (accept) deletes++
            return accept
        }

        override fun globalAction(action: Int): Boolean {
            if (accept) globalActions += action
            return accept
        }

        override fun release() {
            releases++
        }
    }

    private val portrait = ScreenGeometry.Bounds(1080, 2400)

    private fun engine(
        output: RecordingOutput,
        clock: FakeClock,
        ready: () -> Boolean = { true },
        size: () -> ScreenGeometry.Bounds = { portrait },
    ): InjectionEngine = InjectionEngine(ready, size, output, clock::read)

    @Test
    fun `无障碍没开时一个事件都不发，并给出可直接显示的原因`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock(), ready = { false })

        assertFalse(engine.isReady())
        assertNotNull(engine.notReadyReason())
        assertTrue(engine.notReadyReason()!!.contains("无障碍服务未开启"))
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.5f, 0.5f, 1))
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.MOVE, 0.6f, 0.5f, 1))
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.UP, 0.6f, 0.5f, 1))
        assertFalse(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.ENTER, null))
        assertFalse(engine.onWheel(0, 120))
        assertTrue(output.strokes.isEmpty())
        assertTrue(output.texts.isEmpty())
        assertTrue(output.strokes.isEmpty())
    }

    @Test
    fun `点击是一条单点手势，时长至少一个最小点击时长`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock)

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.5f, 0.5f, 1)
        clock.advance(8)
        engine.onPointer(InjectionEngine.PointerAction.UP, 0.5f, 0.5f, 1)

        assertEquals(1, output.strokes.size)
        assertEquals(1, output.strokes[0].points.size)
        assertEquals(ScreenGeometry.PointPx(539.5f, 1199.5f), output.strokes[0].points[0])
        assertTrue(output.strokes[0].durationMs >= 40L)
    }

    @Test
    fun `按住超过长按阈值时注入的是一条长时长手势`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock)

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.5f, 0.5f, 1)
        clock.advance(700)
        engine.onPointer(InjectionEngine.PointerAction.UP, 0.5f, 0.5f, 1)

        assertEquals(1, output.strokes.size)
        assertTrue("长按时长要覆盖按住时间：${output.strokes[0].durationMs}", output.strokes[0].durationMs >= 700L)
    }

    @Test
    fun `拖动按帧合并成一条手势，而不是每个 move 一条`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock)

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0f, 0.5f, 1)
        // 40 个 move、每 1ms 一个：帧长 16ms，所以最多几帧的采样点。
        repeat(40) { index ->
            clock.advance(1)
            engine.onPointer(InjectionEngine.PointerAction.MOVE, (index + 1) * 0.025f, 0.5f, 1)
        }
        clock.advance(20)
        engine.onPointer(InjectionEngine.PointerAction.UP, 1f, 0.5f, 1)

        assertEquals("整段拖动只许有一条手势", 1, output.strokes.size)
        val points = output.strokes[0].points
        assertTrue("按帧合并后点数应远少于 40：${points.size}", points.size in 2..10)
        assertEquals("起点必须是按下点", 0f, points.first().x, 0.01f)
        assertEquals("终点必须是抬起点", 1079f, points.last().x, 0.01f)
        assertEquals(0, engine.pendingPoints)
        assertFalse(engine.isPressing)
    }

    @Test
    fun `长路径超过上限时抽稀但保留首尾`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock, size = { ScreenGeometry.Bounds(2000, 1000) })

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0f, 0.5f, 1)
        repeat(200) { index ->
            clock.advance(20)
            engine.onPointer(InjectionEngine.PointerAction.MOVE, ((index + 1) / 200f), 0.5f, 1)
        }
        clock.advance(20)
        engine.onPointer(InjectionEngine.PointerAction.UP, 1f, 0.5f, 1)

        assertEquals(1, output.strokes.size)
        val points = output.strokes[0].points
        assertTrue("抽稀后不许超过上限：${points.size}", points.size <= 64)
        assertEquals(0f, points.first().x, 0.01f)
        assertEquals(1999f, points.last().x, 0.01f)
    }

    @Test
    fun `releaseAll 清掉按住的键与未完成的手势，之后不再发任何东西`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock)

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.1f, 0.1f, 1)
        clock.advance(100)
        engine.onPointer(InjectionEngine.PointerAction.MOVE, 0.2f, 0.2f, 1)
        engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.LEFT_SHIFT, null)
        assertTrue(engine.pendingPoints > 0)
        assertFalse(engine.held.isEmpty())

        engine.releaseAll()

        assertEquals("未完成手势不许被派发", 0, output.strokes.size)
        assertEquals(1, output.releases)
        assertFalse(engine.isPressing)
        assertEquals(0, engine.pendingPoints)
        assertTrue("按住的键必须清空", engine.held.isEmpty())

        // 清场之后的 move/up 都不该再产生注入（没有按下了）。
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.MOVE, 0.3f, 0.3f, 1))
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.UP, 0.3f, 0.3f, 1))
        assertTrue(output.strokes.isEmpty())
    }

    @Test
    fun `文字只落一次，抬起不重复插入`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())

        assertTrue(engine.onKey(InjectionEngine.KeyAction.TEXT, 0, "中文"))
        assertEquals(listOf("中文"), output.texts)
    }

    @Test
    fun `回车与退格翻译成文字操作，Esc 是系统返回`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())

        assertTrue(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.ENTER, null))
        assertTrue(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.BACKSPACE, null))
        assertTrue(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.ESCAPE, null))
        assertTrue(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.TAB, null))

        assertEquals(listOf("\n", "\t"), output.texts)
        assertEquals(1, output.deletes)
        assertEquals(listOf(InjectionEngine.GlobalAction.BACK), output.globalActions)
        assertTrue("这些键按下后都记在账上", engine.held.containsAll(
            listOf(ScanCodes.ENTER, ScanCodes.BACKSPACE, ScanCodes.ESCAPE, ScanCodes.TAB),
        ))
    }

    @Test
    fun `无障碍表达不了的键返回 false，不假装注入`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())

        assertFalse(engine.onKey(InjectionEngine.KeyAction.DOWN, ScanCodes.ARROW_LEFT, null))
        assertTrue(output.strokes.isEmpty())
        assertTrue(output.texts.isEmpty())
        assertTrue(output.globalActions.isEmpty())
    }

    @Test
    fun `滚轮是反方向的短滑动，正数代表内容向下移动`() {
        val output = RecordingOutput()
        val clock = FakeClock()
        val engine = engine(output, clock)

        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.5f, 0.5f, 1)
        engine.onPointer(InjectionEngine.PointerAction.UP, 0.5f, 0.5f, 1)
        assertTrue(engine.onWheel(0, InjectionEngine.WHEEL_NOTCH))

        val stroke = output.strokes.last()
        assertEquals(2, stroke.points.size)
        assertTrue("内容向下 = 手指向上划：${stroke.points}", stroke.points[0].y > stroke.points[1].y)
        assertEquals(stroke.points[0].x, stroke.points[1].x, 0.01f)
        assertTrue(stroke.durationMs in 1..400)
    }

    @Test
    fun `横向滚轮同理，正数代表内容向右移动`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())
        engine.onPointer(InjectionEngine.PointerAction.DOWN, 0.5f, 0.5f, 1)
        engine.onPointer(InjectionEngine.PointerAction.UP, 0.5f, 0.5f, 1)

        assertTrue(engine.onWheel(InjectionEngine.WHEEL_NOTCH, 0))
        val points = output.strokes.last().points
        assertTrue("内容向右 = 手指向左划：$points", points[0].x > points[1].x)
    }

    @Test
    fun `两轴同时非零的滚轮帧被拒收`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())
        assertFalse(engine.onWheel(120, 120))
        assertFalse(engine.onWheel(0, 0))
        assertTrue(output.strokes.isEmpty())
    }

    @Test
    fun `没有按下时的 move 或 up 不注入`() {
        val output = RecordingOutput()
        val engine = engine(output, FakeClock())
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.MOVE, 0.5f, 0.5f, 1))
        assertFalse(engine.onPointer(InjectionEngine.PointerAction.UP, 0.5f, 0.5f, 1))
        assertTrue(output.strokes.isEmpty())
    }

    @Test
    fun `就绪状态是活值，不会在构造时缓存`() {
        var ready = true
        val output = RecordingOutput()
        val engine = InjectionEngine({ ready }, { portrait }, output, FakeClock()::read)
        assertTrue(engine.isReady())
        assertNull(engine.notReadyReason())
        ready = false
        assertFalse(engine.isReady())
        assertNotNull(engine.notReadyReason())
    }
}
