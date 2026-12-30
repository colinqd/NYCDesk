package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test

/**
 * 滚轮条几何的纯单测：贴右缘中段、约 40dp 宽、屏高约 45%，任何尺寸下都夹在 stage 内。
 */
class WheelBarLayoutTest {

    @Test
    fun portrait_barHugsRightEdgeCenteredAtFortyFivePercentHeight() {
        val rect = WheelBarLayout.rect(1080, 2400, 3f)

        assertEquals("40dp × 3 = 120px", 120, rect.width)
        assertEquals("45% 屏高", 1080, rect.height)
        assertEquals("贴右缘", 1080, rect.right)
        assertEquals(960, rect.left)
        assertEquals("垂直居中", (2400 - 1080) / 2, rect.top)
        assertEquals(rect.top + 1080, rect.bottom)
        assertTrue(rect.inside(1080, 2400))
    }

    @Test
    fun landscape_recomputesOnNewStageSize() {
        val rect = WheelBarLayout.rect(2400, 1080, 3f)

        assertEquals(120, rect.width)
        assertEquals(486, rect.height)
        assertEquals(2400, rect.right)
        assertEquals(2280, rect.left)
        assertTrue(rect.inside(2400, 1080))
        assertNotEquals(rect, WheelBarLayout.rect(1080, 2400, 3f))
    }

    @Test
    fun tinyStage_clampsWidthHeightAndOriginInsideStage() {
        val rect = WheelBarLayout.rect(20, 30, 3f)

        assertTrue("小屏不许撑出 stage：$rect", rect.inside(20, 30))
        assertEquals(20, rect.width)
        assertEquals(14, rect.height)
        assertEquals(0, rect.left)
        assertEquals(20, rect.right)
    }

    @Test
    fun degenerateStage_returnsEmptyRect() {
        assertEquals(DockRect(0, 0, 0, 0), WheelBarLayout.rect(0, 100, 3f))
        assertEquals(DockRect(0, 0, 0, 0), WheelBarLayout.rect(100, 0, 3f))
        assertEquals(DockRect(0, 0, 0, 0), WheelBarLayout.rect(-5, -5, 3f))
        assertEquals(DockRect(0, 0, 0, 0), WheelBarLayout.rect(100, 100, 0f))
        assertEquals(DockRect(0, 0, 0, 0), WheelBarLayout.rect(100, 100, Float.NaN))
    }

    @Test
    fun constants_matchTheAgreedForm() {
        assertEquals(40, WheelBarLayout.WIDTH_DP)
        assertEquals(0.45f, WheelBarLayout.HEIGHT_FRACTION, 1e-6f)
        assertEquals(0.40f, WheelBarLayout.ALPHA, 1e-6f)
    }
}
