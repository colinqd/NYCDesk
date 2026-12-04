package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 视觉语言的那几个数（用户 2026-12-04 的原话是「简洁、美观、清新」，而「统一」得能量出来）。
 *
 * 判据分三类：
 *  1. **对比度**（WCAG 2.1 1.4.3）：承载文字的色对对两种极端背景都要 ≥ 4.5:1。面板是半透明的，
 *     只算一种背景，另一种上就会糊 —— 用户上一版抱怨「太暗、分不清」正是这个成因。
 *  2. **节奏**：圆角与间距是 4dp 的整数倍，触摸目标不小于 48dp。
 *  3. **动效**：200ms 上下、单调、**不过冲**（用户明说不要弹跳）。
 */
class UiPaletteTest {

    private val white = 0xFFFFFFFF.toInt()
    private val black = 0xFF000000.toInt()

    private fun pct(value: Double): String = String.format(java.util.Locale.US, "%.2f:1", value)

    private fun onSurface(ink: Int, backdrop: Int): Double =
        MousePanelPalette.contrastOn(ink, UiPalette.SURFACE_ARGB, backdrop)

    @Test
    fun `前景色在面板底上的两种背景都过 4_5`() {
        val inks = mapOf(
            "主前景" to UiPalette.INK_ARGB,
            "次要前景" to UiPalette.INK_MUTED_ARGB,
            "强调色" to UiPalette.ACCENT_ARGB,
            "危险文字" to UiPalette.DANGER_INK_ARGB,
        )
        for ((name, ink) in inks) {
            for ((bgName, backdrop) in listOf("白色远端" to white, "纯黑区域" to black)) {
                val ratio = onSurface(ink, backdrop)
                assertTrue(
                    "$name 压在 $bgName 上的面板底 = ${pct(ratio)}，要求 ≥ 4.5",
                    ratio >= MousePanelPalette.TEXT_MIN_RATIO,
                )
            }
        }
    }

    @Test
    fun `强调色填充上的字用深墨，不是浅字`() {
        val dark = MousePanelPalette.contrastRatio(UiPalette.ON_ACCENT_INK_ARGB, UiPalette.ACCENT_ARGB)
        val light = MousePanelPalette.contrastRatio(UiPalette.INK_ARGB, UiPalette.ACCENT_ARGB)
        assertTrue("深墨压强调色 = ${pct(dark)}，要求 ≥ 4.5", dark >= MousePanelPalette.TEXT_MIN_RATIO)
        assertTrue("浅字压强调色只有 ${pct(light)}：这正是必须换字色的原因", light < MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun `槽位底色与细边框在面板上是看得见的`() {
        // 不是 WCAG 的边界判据（1dp 的线与 12% 的面本来就不是「元件边界」），而是「别画到看不见」：
        // 素数占比太小就会和面板底糊成一片，用户分不清哪里能点。
        for ((name, backdrop) in listOf("白色远端" to white, "纯黑区域" to black)) {
            val tile = MousePanelPalette.contrastOn(UiPalette.TILE_ARGB, UiPalette.SURFACE_ARGB, backdrop)
            val stroke = MousePanelPalette.contrastOn(UiPalette.STROKE_ARGB, UiPalette.SURFACE_ARGB, backdrop)
            assertTrue("槽位底在 $name 上只有 ${pct(tile)}", tile >= 1.15)
            assertTrue("细边框在 $name 上只有 ${pct(stroke)}", stroke >= 1.15)
        }
    }

    @Test
    fun `颜色判据不是恒真——白字压白底必须红`() {
        // 反向证据：同一个函数、同样的 4.5 阈值，把「前景」换成白色、背景换成纯白面板，
        // 结果必须掉到 1.0 —— 证明上面那些通过不是算出来的假绿。
        val ratio = MousePanelPalette.contrastRatio(white, white)
        assertEquals(1.0, ratio, 0.001)
        assertFalse(ratio >= MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun `圆角与间距落在 4dp 网格上`() {
        assertTrue("面板圆角 ${UiPalette.RADIUS_DP} 不在网格上", UiPalette.RADIUS_DP % UiPalette.GRID_DP == 0)
        assertTrue("按钮圆角 ${UiPalette.RADIUS_TILE_DP} 不在网格上", UiPalette.RADIUS_TILE_DP % UiPalette.GRID_DP == 0)
        for ((name, value) in listOf(
            "网格" to UiPalette.GRID_DP,
            "触摸目标" to UiPalette.TOUCH_DP,
            "槽位" to UiPalette.SLOT_DP,
            "底栏厚度" to UiPalette.DOCK_DP,
            "抽屉与底栏的缝" to UiPalette.SHEET_GAP_DP,
            "与屏幕边缘的留白" to UiPalette.MARGIN_DP,
        )) {
            assertTrue("$name = ${value}dp 不是 ${UiPalette.GRID_DP}dp 的整数倍", value % UiPalette.GRID_DP == 0)
        }
        assertEquals("细边框就是 1dp", 1, UiPalette.STROKE_DP)
        assertTrue("触摸目标 ${UiPalette.TOUCH_DP}dp 小于 48dp", UiPalette.TOUCH_DP >= 48)
        assertTrue("槽位不能比触摸目标小", UiPalette.SLOT_DP >= UiPalette.TOUCH_DP)
    }

    @Test
    fun `抽屉动效 200ms 上下、单调、不过冲`() {
        assertTrue("动效 ${UiPalette.ANIM_MS}ms 太快，看不见", UiPalette.ANIM_MS >= 120)
        assertTrue("动效 ${UiPalette.ANIM_MS}ms 太慢，显得迟钝", UiPalette.ANIM_MS <= 280)
        assertEquals(0f, UiPalette.easeOutCubic(0f), 0.0001f)
        assertEquals(1f, UiPalette.easeOutCubic(1f), 0.0001f)
        var previous = -1f
        var t = 0f
        while (t <= 1.0001f) {
            val value = UiPalette.easeOutCubic(t)
            assertTrue("t=$t 处回头了（${previous} → ${value}）：只有缓动，没有回弹", value >= previous)
            assertTrue("t=$t 处过冲了（$value > 1）：用户明说不要弹跳", value <= 1f + 0.0001f)
            previous = value
            t += 0.05f
        }
        // 缓出的形状：前段比线性快（起步快、收尾稳）。
        assertTrue("ease-out 在中点应当走过一半以上", UiPalette.easeOutCubic(0.5f) > 0.5f)
        assertEquals("越界的 t 也要夹住", 0f, UiPalette.easeOutCubic(-3f), 0.0001f)
        assertEquals(1f, UiPalette.easeOutCubic(9f), 0.0001f)
    }

    @Test
    fun `dp 换算是四舍五入，不是截断`() {
        assertEquals(24, UiPalette.px(UiPalette.GRID_DP * 2, 3f))
        // 3dp × 2.75 = 8.25 → 8（截断也得到 8，但 4dp × 2.75 = 11.0 → 11）
        assertEquals(8, UiPalette.px(3, 2.75f))
        // 5dp × 2.5 = 12.5 → 13：这一条才是「四舍五入」与「截断」的分界，截断会给 12。
        assertEquals(13, UiPalette.px(5, 2.5f))
    }
}
