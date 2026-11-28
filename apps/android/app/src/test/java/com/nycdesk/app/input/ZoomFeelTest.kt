package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 双击后拖动缩放的手感单测：拖 250dp 恰好翻一倍/减半，且与帧率无关。
 *
 * 真机只验「双击后往上拖画面变大、往下拖变小、松手停住」，倍数关系与帧率无关性在这里钉。
 */
class ZoomFeelTest {

    @Test
    fun dragUpOneFullStretchDoubles() {
        // 向上 250dp（dp=px，density=1）→ 恰好 2 倍：这是用户能预期的整数关系。
        assertEquals(2f, ZoomFeel.factorForDrag(-ZoomFeel.FULL_FACTOR_DRAG_DP, 1f), 1e-4f)
    }

    @Test
    fun dragDownOneFullStretchHalves() {
        assertEquals(0.5f, ZoomFeel.factorForDrag(ZoomFeel.FULL_FACTOR_DRAG_DP, 1f), 1e-4f)
    }

    @Test
    fun sameTotalDragIsFrameRateIndependent() {
        // 一帧拖满 250dp 与十帧各拖 25dp，乘起来必须一样：掉帧不该改变放大量。
        val oneStep = ZoomFeel.factorForDrag(-250f, 1f)
        var manySteps = 1f
        repeat(10) { manySteps *= ZoomFeel.factorForDrag(-25f, 1f) }
        assertEquals(oneStep, manySteps, 1e-3f)
    }

    @Test
    fun densityScalesThePixelInput() {
        // 同样「拖 250dp」，在 density=2.75 的机器上是 687.5px：倍数必须与 density=1 时一致。
        assertEquals(
            ZoomFeel.factorForDrag(-250f, 1f),
            ZoomFeel.factorForDrag(-250f * 2.75f, 2.75f),
            1e-4f,
        )
    }

    @Test
    fun badInputsLeaveTheZoomUntouched() {
        assertEquals(1f, ZoomFeel.factorForDrag(0f, 1f), 1e-6f)
        assertEquals(1f, ZoomFeel.factorForDrag(Float.NaN, 1f), 1e-6f)
        // 步长未知（pxPerDp<=0）时不许返回 0 或 NaN：那会让画面缩成一点或整块消失。
        assertEquals(1f, ZoomFeel.factorForDrag(-100f, 0f), 1e-6f)
    }
}
