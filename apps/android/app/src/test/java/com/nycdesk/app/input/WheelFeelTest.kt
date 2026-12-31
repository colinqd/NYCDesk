package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Test

/**
 * 滚轮手感换算的纯函数单测。
 *
 * 这里钉的是**锚点**：拖动步长 48 屏幕像素/格（触屏滚轮 30–60px/格量级）、两轴优先比值。
 */
class WheelFeelTest {

    @Test
    fun dragStep_isInTouchWheelRange() {
        assertEquals("拖动步长锚点：48px/格", 48f, WheelFeel.DRAG_STEP_PX, 0f)
        assertTrue(
            "应在触屏滚轮 30–60px/格量级内（实际 ${WheelFeel.DRAG_STEP_PX}）",
            WheelFeel.DRAG_STEP_PX in 30f..60f,
        )
    }

    @Test
    fun dragStep_fiveHundredFiftyPxIsElevenNotches() {
        // NYCD-490 真机复测锚点：550px 竖拖（旧 140px/格 = 3 格）→ 11 格。
        assertEquals(11, (550f / WheelFeel.DRAG_STEP_PX).toInt())
    }

    @Test
    fun axis_clearlyDominantSideWinsAlone() {
        // 横向位移明显大于纵向：只走 hwheel（远端 Chrome 会两轴一起吃，表现为斜着飘）。
        assertEquals(WheelFeel.Axis.HORIZONTAL, WheelFeel.axisOf(120f, 20f))
        assertEquals(WheelFeel.Axis.VERTICAL, WheelFeel.axisOf(20f, 120f))
        // 45° 斜划与轻微偏斜都仍算「两轴」：真实斜滚不该被吞掉一轴。
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(120f, 120f))
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(100f, 70f))
        assertEquals(WheelFeel.Axis.HORIZONTAL, WheelFeel.axisOf(-150f, 5f))
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(0f, 0f))
    }
}
