package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Before
import org.junit.Test

/**
 * 半透明滚轮条的纯逻辑单测：拖动 → 线性 48px/格 delta（与快慢无关）、点上半/下半 → ±1 格、
 * 灵敏度与边界夹取。零 Android 依赖，不靠墙钟。
 */
class WheelBarControllerTest {

    private lateinit var controller: WheelBarController
    private val deltas = mutableListOf<Int>()

    @Before
    fun setUp() {
        deltas.clear()
        // 步长直接用 WheelFeel.DRAG_STEP_PX（48px），与生产路径逐位一致。
        controller = WheelBarController(
            barHeightPx = 400f,
            wheelStepPx = WheelFeel.DRAG_STEP_PX,
            wheelUnit = 120,
            tapSlopPx = 12f,
        )
        controller.onWheel = { delta -> deltas += delta }
    }

    private fun notches(): Int = deltas.sumOf { kotlin.math.abs(it) / 120 }

    /** 拖 [totalPx]：均分成 [frames] 帧（默认每帧 4px）。 */
    private fun drag(fromY: Float, totalPx: Float, frames: Int = (kotlin.math.abs(totalPx) / 4f).toInt()) {
        var y = fromY
        controller.down(10f, y)
        val step = totalPx / frames
        repeat(frames) {
            y += step
            controller.move(10f, y)
        }
        controller.up(10f, y)
    }

    @Test
    fun dragDown_fortyEightPxEmitsOnePositiveNotch() {
        drag(fromY = 100f, totalPx = 48f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun dragDown_ninetySixPxEmitsTwoPositiveNotches() {
        drag(fromY = 100f, totalPx = 96f)

        assertEquals(2, notches())
        assertTrue("向下拖 = 正 delta（内容下移），实际 $deltas", deltas.all { it > 0 })
    }

    @Test
    fun dragUp_fortyEightPxEmitsOneNegativeNotch() {
        drag(fromY = 300f, totalPx = -48f)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun drag_550pxEmitsElevenNotches() {
        // NYCD-490 真机口径：550px 竖拖旧映射只滚 3 格；新映射 550 / 48 = 11.45 → 11 格。
        drag(fromY = 1100f, totalPx = 550f)

        assertEquals(11, notches())
        assertTrue(deltas.all { it > 0 })
    }

    @Test
    fun drag_subStepAccumulatesAcrossFrames() {
        controller.down(10f, 100f)
        repeat(11) {
            controller.move(10f, 100f + (it + 1) * 4f)
        }
        assertTrue("44px 不足一格，不该提前出格", deltas.isEmpty())
        controller.move(10f, 148f)
        assertEquals(listOf(120), deltas)
    }

    @Test
    fun drag_remainderDiscardedAtLift() {
        // 拖 60px（一格 + 12px 余量）抬手：只出一格，不补第二格。
        drag(fromY = 100f, totalPx = 60f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun drag_sameDistanceFastOrSlowEmitsSameNotches() {
        val slow = mutableListOf<Int>()
        val fast = mutableListOf<Int>()
        val slowController = WheelBarController(barHeightPx = 400f, wheelStepPx = WheelFeel.DRAG_STEP_PX, tapSlopPx = 12f)
        val fastController = WheelBarController(barHeightPx = 400f, wheelStepPx = WheelFeel.DRAG_STEP_PX, tapSlopPx = 12f)
        slowController.onWheel = { slow += it }
        fastController.onWheel = { fast += it }
        for ((c, frames) in listOf(slowController to 110, fastController to 4)) {
            var y = 100f
            c.down(10f, y)
            repeat(frames) {
                y += 550f / frames
                c.move(10f, y)
            }
            c.up(10f, y)
        }
        assertEquals("线性映射：同样 550px，快拖与慢拖格数必须一致", 11, slow.sumOf { kotlin.math.abs(it) / 120 })
        assertEquals(11, fast.sumOf { kotlin.math.abs(it) / 120 })
    }

    @Test
    fun drag_finalLiftPositionCountsTowardNotches() {
        // 末次 MOVE 停在 239.2px、UP 落在 240px（input swipe 的真实现场）：总位移 240px = 5 格。
        controller.down(10f, 100f)
        controller.move(10f, 339.2f)
        controller.up(10f, 340f)

        assertEquals(5, notches())
    }

    @Test
    fun drag_downThenUpWithoutMove_stillEmitsByTotalDistance() {
        controller.down(10f, 100f)
        controller.up(10f, 340f)

        assertEquals(5, notches())
    }

    @Test
    fun tapUpperHalf_emitsPositiveNotch() {
        controller.down(10f, 50f)
        controller.up(10f, 50f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun tapLowerHalf_emitsNegativeNotch() {
        controller.down(10f, 350f)
        controller.up(10f, 350f)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun tapExactlyAtMidline_isLowerHalf() {
        controller.down(10f, 200f)
        controller.up(10f, 200f)

        assertEquals(listOf(-120), deltas)
    }

    @Test
    fun tapWithSubSlopJitter_emitsExactlyOneNotch() {
        controller.down(10f, 50f)
        controller.move(10f, 58f)   // 8px < 12px slop：仍是轻点
        controller.up(10f, 58f)

        assertEquals("轻点抖动不能先出拖动格再补轻点格", listOf(120), deltas)
    }

    @Test
    fun dragBeyondSlop_emitsNoTapNotchOnLift() {
        // 60px 拖（1 格 + 12px 余量），已经越过 slop → 抬手不得再补一格。
        drag(fromY = 100f, totalPx = 60f)

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun sensitivity_scalesDisplacementBeforeNotch() {
        controller.wheelSensitivity = 2f
        drag(fromY = 100f, totalPx = 24f)   // 24px × 2 = 48px = 一格

        assertEquals(listOf(120), deltas)
    }

    @Test
    fun sensitivity_halfNeedsDoubleDistance() {
        controller.wheelSensitivity = 0.5f
        drag(fromY = 100f, totalPx = 96f)   // 96px × 0.5 = 48px = 一格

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
    fun cancel_ignoresStrayMoves() {
        controller.down(10f, 300f)
        controller.move(10f, 240f)
        controller.cancel()
        val afterCancel = deltas.size
        controller.move(10f, 100f)
        controller.up(10f, 100f)
        assertEquals("取消之后的手势残片不许再出格", afterCancel, deltas.size)
    }
}
