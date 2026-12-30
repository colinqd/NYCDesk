package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import androidx.test.core.app.ApplicationProvider
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * 半透明滚轮条的真实视图行为（Robolectric）：
 * 只消费自己矩形内的触摸、条外手势照常落到输入面、条上不触发 onTrack/onTap/按键/键盘，
 * 以及轻点上半/下半与慢拖的 delta。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xxhdpi")
class WheelBarViewTest {

    private val density = 3f
    private val stageW = 1080
    private val stageH = 1920

    private class Stage(
        val root: FrameLayout,
        val pad: InputPadView,
        val bar: WheelBarView,
    )

    private fun buildStage(visible: Boolean = true): Stage {
        val ctx = ApplicationProvider.getApplicationContext<Context>()
        val root = FrameLayout(ctx)
        val pad = InputPadView(ctx).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            )
        }
        root.addView(pad)
        val rect = WheelBarLayout.rect(stageW, stageH, density)
        val bar = WheelBarView(ctx).apply {
            layoutParams = FrameLayout.LayoutParams(rect.width, rect.height).apply {
                gravity = Gravity.TOP or Gravity.START
                leftMargin = rect.left
                topMargin = rect.top
            }
            visibility = if (visible) View.VISIBLE else View.GONE
        }
        root.addView(bar)
        root.measure(
            View.MeasureSpec.makeMeasureSpec(stageW, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(stageH, View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, stageW, stageH)
        return Stage(root, pad, bar)
    }

    /** 把一串触摸事件发给 stage 根视图；downTime 固定 0，时钟由调用方推进。 */
    private class Touch(private val root: View) {
        private var clock = 0L

        private fun send(action: Int, x: Float, y: Float) {
            val event = MotionEvent.obtain(0L, clock, action, x, y, 0)
            root.dispatchTouchEvent(event)
            event.recycle()
        }

        fun down(x: Float, y: Float) {
            clock = 0L
            send(MotionEvent.ACTION_DOWN, x, y)
        }

        fun move(x: Float, y: Float, dt: Long = 16L) {
            clock += dt
            send(MotionEvent.ACTION_MOVE, x, y)
        }

        fun up(x: Float, y: Float) {
            clock += 16L
            send(MotionEvent.ACTION_UP, x, y)
        }

        fun tap(x: Float, y: Float) {
            down(x, y)
            clock = 80L
            send(MotionEvent.ACTION_UP, x, y)
        }
    }

    private fun tap(root: View, x: Float, y: Float) {
        Touch(root).tap(x, y)
    }

    @Test
    fun barSitsAtRightEdgeMiddleWithTranslucentAlpha() {
        val s = buildStage()
        val rect = WheelBarLayout.rect(stageW, stageH, density)

        assertEquals(rect.left, s.bar.left)
        assertEquals(rect.top, s.bar.top)
        assertEquals(rect.width, s.bar.width)
        assertEquals(rect.height, s.bar.height)
        assertEquals("贴右缘", stageW, s.bar.right)
        assertEquals(0.40f, s.bar.alpha, 1e-6f)
    }

    @Test
    fun touchOutsideBar_reachesInputPadAndBarStaysSilent() {
        val s = buildStage()
        val tracks = mutableListOf<String>()
        val taps = mutableListOf<String>()
        val deltas = mutableListOf<Int>()
        s.pad.onTrack = { x, y -> tracks += "$x,$y" }
        s.pad.onTap = { x, y -> taps += "$x,$y" }
        s.bar.onWheel = { deltas += it }

        tap(s.root, 540f, 960f)

        assertTrue("条外触摸必须照常落到输入面（实际 $tracks）", tracks.isNotEmpty())
        assertTrue("条外轻点仍触发 onTap（键盘弹出路径不变）", taps.isNotEmpty())
        assertTrue("条外触摸不许让滚轮条出格", deltas.isEmpty())
    }

    @Test
    fun tapUpperHalf_emitsUpNotchAndNeverTouchesInputPad() {
        val s = buildStage()
        val padEvents = mutableListOf<String>()
        val deltas = mutableListOf<Int>()
        s.pad.onTrack = { _, _ -> padEvents += "track" }
        s.pad.onTap = { _, _ -> padEvents += "tap" }
        s.pad.onButton = { button, _, _, down, _ -> padEvents += "$button:$down" }
        s.bar.onWheel = { deltas += it }

        // 条上半（矩形 top=528，mid=960）：y=600 在上半。
        tap(s.root, 1020f, 600f)

        assertEquals(listOf(120), deltas)
        assertTrue("条上不触发 onTrack/onTap/按键（键盘不许弹），实际 $padEvents", padEvents.isEmpty())
    }

    @Test
    fun tapLowerHalf_emitsDownNotch() {
        val s = buildStage()
        val deltas = mutableListOf<Int>()
        s.bar.onWheel = { deltas += it }

        tap(s.root, 1020f, 1300f)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun dragUpOnBar_emitsNegativeNotchPerFortyDp() {
        val s = buildStage()
        val deltas = mutableListOf<Int>()
        val padEvents = mutableListOf<String>()
        s.bar.onWheel = { deltas += it }
        s.pad.onTrack = { _, _ -> padEvents += "track" }
        s.pad.onTap = { _, _ -> padEvents += "tap" }

        // 密度 3：40dp = 120px；每帧 15px/16ms = 937.5px/s < 1200px/s（400dp/s）→ 慢速步长 120px。
        var y = 1300f
        val touch = Touch(s.root)
        touch.down(1020f, y)
        repeat(8) {
            y -= 15f
            touch.move(1020f, y)
        }
        touch.up(1020f, y)

        assertEquals("手指上拖 40dp = 负一格（页面向下滚）", listOf(-120), deltas)
        assertTrue("条上拖动不许触发输入面任何语义，实际 $padEvents", padEvents.isEmpty())
    }

    @Test
    fun hiddenBar_doesNotConsumeTouches() {
        val s = buildStage(visible = false)
        val tracks = mutableListOf<String>()
        val deltas = mutableListOf<Int>()
        s.pad.onTrack = { x, y -> tracks += "$x,$y" }
        s.bar.onWheel = { deltas += it }

        tap(s.root, 1020f, 960f)

        assertEquals(View.GONE, s.bar.visibility)
        assertTrue("隐藏时条不吃触摸：触摸必须落到输入面（实际 $tracks）", tracks.isNotEmpty())
        assertTrue("隐藏时不许出格", deltas.isEmpty())
    }
}
