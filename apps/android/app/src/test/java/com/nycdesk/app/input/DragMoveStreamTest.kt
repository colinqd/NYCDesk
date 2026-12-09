package com.nycdesk.app.input

import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.view.LetterboxFit
import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 单指拖动 → 绝对定位帧的**发送侧全链**（NYCD-200）。
 *
 * 为什么要有这一条：真机报「指针不随单指移动」时，定位只做了两半——
 * [TouchGestureTrackerTest] 验「判定器交了位置」，[InputCoalescerTest] 验「队列行为」，
 * 中间那一段（位置 → 归一化 → 成帧 → 交给发送口）没有一条用例跨过去。真机上它若
 * 少一环（例如归一化入口为空、或整段拖动攒成抬手一条），两边各自的用例仍然全绿。
 *
 * 口径固定为绝对值：协议里 `x_norm/y_norm` 是 0..10000 的**绝对**归一坐标，
 * 拖动期间的每一帧都要落地（宿主按「最后一次为准」应用，不做吃掉小位移的阈值去重）。
 */
class DragMoveStreamTest {

    private fun xNorm(frame: String): Int =
        Regex("\"x_norm\":(\\d+)").find(frame)?.groupValues?.get(1)?.toInt()
            ?: error("帧里没有 x_norm：$frame")

    @Test
    fun dragOf100px_emitsMonotonicAbsoluteMoves_onePerTouchFrame() {
        val tracker = TouchGestureTracker()
        val planner = PointerMotionPlanner()
        val coalescer = InputCoalescer()
        // 输入面 1000×1000、无黑边：1 本端像素 = 10 个归一化单位，便于逐位断言。
        val fit = LetterboxFit(contentWidth = 1000.0, contentHeight = 1000.0, offsetX = 0.0, offsetY = 0.0)
        var seq = 0L
        val wire = mutableListOf<String>()

        tracker.onTrack = { x, y ->
            planner.absolutePosition(fit, x, y)?.let { point ->
                coalescer.submitMove(Msg.mouseMove(++seq, point))
                coalescer.drain { frame ->
                    wire += frame
                    true
                }
            }
        }

        tracker.down(100f, 500f, timeMs = 0L)
        // 20 帧走 100px（每帧 5px，约 60Hz 的一小段拖动）。
        for (i in 1..20) tracker.move(100f + i * 5f, 500f, timeMs = i * 16L)

        // 按下那一帧 + 每一步一帧：整段拖动一条都不能攒着、也不能被阈值去重吃掉。
        assertEquals("拖动 100px 必须逐帧产生绝对定位帧", 21, wire.size)
        val xs = wire.map(::xNorm)
        assertEquals("x_norm 必须随手指单调推进", xs.sorted(), xs)
        assertEquals(1000, xs.first())  // 落点 (100,500) → (1000, 5000)
        assertEquals(2000, xs.last())
        assertEquals("同一落点内的抖动不该产生第二条", xs.distinct().size, xs.size)
    }

    @Test
    fun tapBeforeDragStillDeclaresLandingPoint() {
        val tracker = TouchGestureTracker()
        val planner = PointerMotionPlanner()
        val fit = LetterboxFit(contentWidth = 1000.0, contentHeight = 1000.0, offsetX = 0.0, offsetY = 0.0)
        val tracks = mutableListOf<String>()

        tracker.onTrack = { x, y ->
            planner.absolutePosition(fit, x, y)?.let { tracks += "${it.x},${it.y}" }
        }

        // 同一根手指：按下 → 拖过阈值。第二场手势从新落点起算，去重基准不能跟着上一场走。
        tracker.down(100f, 500f, timeMs = 0L)
        tracker.move(300f, 500f, timeMs = 100L)
        tracker.move(300f, 500f, timeMs = 120L)  // 落点未变：不发第二条
        tracker.up(300f, 500f, timeMs = 150L)
        tracker.down(300f, 500f, timeMs = 900L)
        tracker.move(700f, 900f, timeMs = 1000L)

        assertEquals(listOf("1000,5000", "3000,5000", "7000,9000"), tracks)
    }
}
