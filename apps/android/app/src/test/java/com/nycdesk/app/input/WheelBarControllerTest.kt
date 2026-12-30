package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Before
import org.junit.Test

/**
 * 半透明滚轮条的纯逻辑单测：拖动 → delta、点上半/下半 → ±1 格、速度自适应、抬手惯性、
 * 灵敏度与边界夹取。零 Android 依赖，时间戳由测试显式给，不靠墙钟。
 */
class WheelBarControllerTest {

    private lateinit var controller: WheelBarController
    private val deltas = mutableListOf<Int>()

    @Before
    fun setUp() {
        deltas.clear()
        // density=1：40dp = 40px，与 WheelFeel 的慢速步长逐位一致。
        controller = WheelBarController(
            barHeightPx = 400f,
            wheelStepPx = 40f,
            wheelUnit = 120,
            tapSlopPx = 12f,
        )
        controller.onWheel = { delta -> deltas += delta }
    }

    private fun notches(): Int = deltas.sumOf { kotlin.math.abs(it) / 120 }

    /** 慢速匀速拖 [totalPx]：每帧 5px/16ms = 312.5px/s ≤ 400dp/s → 步长恒为 40px。 */
    private fun slowDrag(fromY: Float, totalPx: Float, frames: Int = (kotlin.math.abs(totalPx) / 5f).toInt()) {
        var clock = 0L
        var y = fromY
        controller.down(10f, y, clock)
        val step = totalPx / frames
        repeat(frames) {
            clock += 16L
            y += step
            controller.move(10f, y, clock)
        }
        controller.up(10f, y, clock + 16L)
    }

    @Test
    fun dragDown_fortyPxEmitsOnePositiveNotch() {
        slowDrag(fromY = 100f, totalPx = 40f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun dragDown_eightyPxEmitsTwoPositiveNotches() {
        slowDrag(fromY = 100f, totalPx = 80f)

        assertEquals(2, notches())
        assertTrue("向下拖 = 正 delta（内容下移），实际 $deltas", deltas.all { it > 0 })
    }

    @Test
    fun dragUp_fortyPxEmitsOneNegativeNotch() {
        slowDrag(fromY = 300f, totalPx = -40f)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun drag_subStepAccumulatesAcrossFrames() {
        var clock = 0L
        controller.down(10f, 100f, clock)
        repeat(7) {
            clock += 16L
            controller.move(10f, 100f + (it + 1) * 5f, clock)
        }
        assertTrue("35px 不足一格，不该提前出格", deltas.isEmpty())
        clock += 16L
        controller.move(10f, 140f, clock)
        assertEquals(listOf(120), deltas)
    }

    @Test
    fun drag_remainderDiscardedAtLift() {
        // 拖 50px（一格 + 10px 余量）后慢速抬手：只出一格，不补第二格。
        slowDrag(fromY = 100f, totalPx = 50f)

        assertEquals(listOf(120), deltas)
        assertFalse("慢速抬手不该有惯性", controller.isInertiaActive)
    }

    @Test
    fun tapUpperHalf_emitsPositiveNotch() {
        controller.down(10f, 50f, 0L)
        controller.up(10f, 50f, 80L)

        assertEquals(listOf(120), deltas)
        assertFalse(controller.isInertiaActive)
    }

    @Test
    fun tapLowerHalf_emitsNegativeNotch() {
        controller.down(10f, 350f, 0L)
        controller.up(10f, 350f, 80L)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun tapExactlyAtMidline_isLowerHalf() {
        controller.down(10f, 200f, 0L)
        controller.up(10f, 200f, 80L)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun tapWithSubSlopJitter_emitsExactlyOneNotch() {
        controller.down(10f, 50f, 0L)
        controller.move(10f, 58f, 16L)   // 8px < 12px slop：仍是轻点
        controller.up(10f, 58f, 80L)

        assertEquals("轻点抖动不能先出拖动格再补轻点格", listOf(120), deltas)
    }

    @Test
    fun dragBeyondSlop_emitsNoTapNotchOnLift() {
        // 60px 慢拖（1 格 + 20px 余量），已经越过 slop → 抬手不得再补一格。
        slowDrag(fromY = 100f, totalPx = 60f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun speedAdaptive_fasterDragEmitsMoreNotchesOverSameDistance() {
        fun countFor(framePx: Float, frameMs: Long): Int {
            val local = mutableListOf<Int>()
            val c = WheelBarController(barHeightPx = 400f, wheelStepPx = 40f, tapSlopPx = 12f)
            c.onWheel = { local += it }
            var clock = 0L
            var y = 100f
            c.down(10f, y, clock)
            val frames = (200f / framePx).toInt()
            repeat(frames) {
                clock += frameMs
                y += framePx
                c.move(10f, y, clock)
            }
            c.up(10f, y, clock + 1L)
            return local.sumOf { kotlin.math.abs(it) / 120 }
        }
        val slow = countFor(framePx = 4f, frameMs = 50L)    // 80px/s
        val fast = countFor(framePx = 10f, frameMs = 2L)    // 5000px/s
        assertTrue("慢划至少出一格（实际 $slow）", slow >= 1)
        assertTrue("同样 200px，快划（$fast 格）必须明显多于慢划（$slow 格）", fast > slow * 2)
    }

    @Test
    fun inertia_afterQuickFlickKeepsEmittingThenStops() {
        // 每帧 6px/10ms = 600px/s：高于 400px/s 惯性门槛，但 100ms 时只到 1 格（不会一上来就顶到 10 格上限）。
        controller.down(10f, 300f, 0L)
        controller.move(10f, 294f, 10L)
        controller.move(10f, 288f, 20L)
        controller.move(10f, 282f, 30L)
        controller.move(10f, 276f, 40L)
        controller.move(10f, 270f, 50L)   // 累计 -30px，已越过 slop 并出过一格
        val beforeUp = deltas.sum()
        controller.up(10f, 270f, 50L)

        assertTrue("末速度 600px/s 应当甩出惯性", controller.isInertiaActive)
        assertTrue("第一次推进就该补齐格数并继续走", controller.advanceInertia(150L))
        val afterAdvance = deltas.sum()
        assertTrue(
            "惯性必须继续向同一方向出格（抬手前 $beforeUp，100ms 后 $afterAdvance）",
            afterAdvance < beforeUp,
        )
        controller.advanceInertia(50L + WheelFeel.INERTIA_MAX_DURATION_MS + 5L)
        assertFalse("超过 600ms 不该还在走", controller.isInertiaActive)
        val settled = deltas.sum()
        assertFalse("停下之后不再发格", controller.advanceInertia(50L + 5_000L))
        assertEquals(settled, deltas.sum())
    }

    @Test
    fun inertia_cappedAtOneScreen() {
        controller.down(10f, 400f, 0L)
        controller.move(10f, 300f, 16L)   // -100px/16ms = -6250px/s
        controller.up(10f, 300f, 16L)
        val beforeInertia = notches()
        controller.advanceInertia(16L + WheelFeel.INERTIA_MAX_DURATION_MS)
        assertEquals(
            WheelFeel.INERTIA_MAX_NOTCHES,
            notches() - beforeInertia,
        )
    }

    @Test
    fun inertia_notTriggeredBySlowRelease() {
        slowDrag(fromY = 300f, totalPx = -50f)

        assertFalse("慢速抬手不该继续滚", controller.isInertiaActive)
    }

    @Test
    fun downStopsInertia() {
        controller.down(10f, 300f, 0L)
        controller.move(10f, 220f, 16L)   // -80px/16ms = -5000px/s
        controller.up(10f, 220f, 16L)
        assertTrue(controller.isInertiaActive)

        controller.down(10f, 100f, 100L)
        assertFalse("再次按下必须掐掉惯性", controller.isInertiaActive)
        assertFalse("掐掉之后推进不发格", controller.advanceInertia(500L))
    }

    @Test
    fun sensitivity_scalesDisplacementBeforeNotch() {
        controller.wheelSensitivity = 2f
        slowDrag(fromY = 100f, totalPx = 20f)   // 20px × 2 = 40px = 一格

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun sensitivity_isClampedToRange() {
        controller.wheelSensitivity = 10f
        assertEquals(WheelFeel.MAX_WHEEL_SENSITIVITY, controller.wheelSensitivity, 1e-6f)
        controller.wheelSensitivity = 0.1f
        assertEquals(WheelFeel.MIN_WHEEL_SENSITIVITY, controller.wheelSensitivity, 1e-6f)
        controller.wheelSensitivity = Float.NaN
        assertTrue(
            "非法值必须落到范围内（不能是 NaN）",
            controller.wheelSensitivity in WheelFeel.MIN_WHEEL_SENSITIVITY..WheelFeel.MAX_WHEEL_SENSITIVITY,
        )
    }

    @Test
    fun sensitivity_constructorValueIsClampedAndNeverNaN() {
        val high = WheelBarController(sensitivity = 99f)
        assertEquals(WheelFeel.MAX_WHEEL_SENSITIVITY, high.wheelSensitivity, 1e-6f)
        val nan = WheelBarController(sensitivity = Float.NaN)
        assertEquals(WheelFeel.DEFAULT_WHEEL_SENSITIVITY, nan.wheelSensitivity, 1e-6f)
    }

    @Test
    fun cancel_clearsInertiaAndIgnoresStrayMoves() {
        controller.down(10f, 300f, 0L)
        controller.move(10f, 220f, 16L)
        controller.cancel()
        assertFalse(controller.isInertiaActive)
        val afterCancel = deltas.size
        controller.move(10f, 100f, 32L)
        controller.up(10f, 100f, 48L)
        assertEquals("取消之后的手势残片不许再出格", afterCancel, deltas.size)
    }
}
