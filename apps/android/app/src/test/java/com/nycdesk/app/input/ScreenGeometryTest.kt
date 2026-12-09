package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 坐标换算：四个旋转方向 + 不同分辨率。
 *
 * 每条断言都对应一种「真机上只会表现为点偏了」的错法，而不是为了凑覆盖率：
 *   - 90°/270° 宽高没互换 → 横向点击落到屏幕外；
 *   - 用会话开始时的尺寸 → 转屏后整条映射偏移；
 *   - 归一坐标乘 `width` 而不是 `width - 1` → 最右边一列点不到。
 */
class ScreenGeometryTest {

    @Test
    fun `自然方向 1080x2400 在四个旋转下得到当前方向宽高`() {
        assertEquals(ScreenGeometry.Bounds(1080, 2400), ScreenGeometry.orientedBounds(1080, 2400, 0))
        assertEquals(ScreenGeometry.Bounds(2400, 1080), ScreenGeometry.orientedBounds(1080, 2400, 90))
        assertEquals(ScreenGeometry.Bounds(1080, 2400), ScreenGeometry.orientedBounds(1080, 2400, 180))
        assertEquals(ScreenGeometry.Bounds(2400, 1080), ScreenGeometry.orientedBounds(1080, 2400, 270))
    }

    @Test
    fun `同一个归一中心点在横屏时 x 与 y 互换后的像素位置`() {
        val portrait = ScreenGeometry.orientedBounds(1080, 2400, 0)
        val landscape = ScreenGeometry.orientedBounds(1080, 2400, 90)
        assertEquals(ScreenGeometry.PointPx(539.5f, 1199.5f), ScreenGeometry.toPixels(0.5f, 0.5f, portrait.width, portrait.height))
        assertEquals(ScreenGeometry.PointPx(1199.5f, 539.5f), ScreenGeometry.toPixels(0.5f, 0.5f, landscape.width, landscape.height))
    }

    @Test
    fun `不同分辨率下角点落在真实边界内`() {
        val tablet = ScreenGeometry.orientedBounds(2560, 1600, 0)
        assertEquals(ScreenGeometry.PointPx(2559f, 0f), ScreenGeometry.toPixels(1f, 0f, tablet.width, tablet.height))
        assertEquals(ScreenGeometry.PointPx(0f, 1599f), ScreenGeometry.toPixels(0f, 1f, tablet.width, tablet.height))

        val rotated = ScreenGeometry.orientedBounds(2560, 1600, 90)
        assertEquals(1600, rotated.width)
        assertEquals(2560, rotated.height)
        assertEquals(ScreenGeometry.PointPx(1599f, 0f), ScreenGeometry.toPixels(1f, 0f, rotated.width, rotated.height))
    }

    @Test
    fun `缓存了错误方向的几何时结果必然不同 —— 这是这条换算存在的理由`() {
        // 同一台手机转成横屏（rotation 90），如果还按纵向 1080x2400 算：
        val stale = ScreenGeometry.orientedBounds(1080, 2400, 0)
        val live = ScreenGeometry.orientedBounds(1080, 2400, 90)
        val wrong = ScreenGeometry.toPixels(1f, 0.5f, stale.width, stale.height)
        val right = ScreenGeometry.toPixels(1f, 0.5f, live.width, live.height)
        assertNotEquals(wrong, right)
        assertEquals("用错方向时横坐标会停在 1080 内", 1079f, wrong.x)
        assertEquals("用对方向时最右边是 2399", 2399f, right.x)
    }

    @Test
    fun `归一坐标越界被夹紧而不是落到屏外`() {
        val point = ScreenGeometry.toPixels(-0.5f, 1.2f, 1080, 2400)
        assertEquals(ScreenGeometry.PointPx(0f, 2399f), point)
        assertTrue(ScreenGeometry.toPixels(0.5f, 0.5f, 0, 0) == ScreenGeometry.PointPx(0f, 0f))
    }

    @Test
    fun `非法旋转值按 0 处理`() {
        assertEquals(0, ScreenGeometry.canonicalRotation(45))
        assertEquals(ScreenGeometry.Bounds(1080, 2400), ScreenGeometry.orientedBounds(1080, 2400, 45))
    }
}
