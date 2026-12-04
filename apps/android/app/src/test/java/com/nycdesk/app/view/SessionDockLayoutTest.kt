package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 底栏与「更多」抽屉的几何（用户点名的两组像素：竖屏 1080×2400、横屏 2400×1080）。
 *
 * 真机上能验证的只有「手指点不点得到」，而「抽屉压住底栏」「槽位被推出屏幕」是纯几何：
 * 它们错了，功能在代码里全对、用户还是点不到，排查只能靠手指在真机上一点点试。
 *
 * 坐标一律 px；density 取 3.0（xxhdpi，1080p 安卓机最常见的一档）。
 */
class SessionDockLayoutTest {

    private val density = 3.0f

    private val portraitWidth = 1080
    private val portraitHeight = 2400
    private val landscapeWidth = 2400
    private val landscapeHeight = 1080

    private fun bar(w: Int, h: Int, slots: Int = SessionDock.SLOT_MAX, d: Float = density) =
        SessionDockLayout.bar(w, h, d, slots)

    /** 「更多」抽屉想要的内容高度（MainActivity.MORE_SHEET_HEIGHT_DP）。 */
    private val drawerHeightDp = 420

    private fun drawer(w: Int, h: Int, slots: Int = SessionDock.SLOT_MAX, d: Float = density) =
        SessionDockLayout.sheet(w, h, d, bar(w, h, slots, d), 0, drawerHeightDp)

    private fun minTargetPx(d: Float = density) = UiPalette.px(UiPalette.TOUCH_DP, d)

    private fun assertSane(name: String, w: Int, h: Int, slots: Int, d: Float = density) {
        val b = bar(w, h, slots, d)
        val drawerRect = drawer(w, h, slots, d)
        val d2 = drawerRect
        assertTrue("$name 底栏跑出屏幕：$b（屏 ${w}x$h）", b.inside(w, h))
        assertTrue("$name 抽屉跑出屏幕：$d2（屏 ${w}x$h）", d2.inside(w, h))
        assertFalse("$name 抽屉压在底栏上：$d2 vs $b", d2.overlaps(b))
        assertTrue("$name 抽屉必须有面积（否则用户点开看不到东西）：$d2", d2.width > 0 && d2.height > 0)
        assertTrue("$name 底栏必须有面积：$b", b.width > 0 && b.height > 0)

        val rects = SessionDockLayout.slots(b, slots, d)
        assertEquals("每枚槽位一个矩形", slots, rects.size)
        for ((index, rect) in rects.withIndex()) {
            assertTrue("$name 第 $index 枚槽位不在底栏里：$rect vs $b", b.contains(rect))
            assertTrue(
                "$name 第 $index 枚槽位的触摸目标只有 ${rect.width}x${rect.height}，小于 ${minTargetPx(d)}px",
                rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
            )
            for (other in index + 1 until rects.size) {
                assertFalse("$name 第 $index 与第 $other 枚槽位重叠：$rect vs ${rects[other]}", rect.overlaps(rects[other]))
            }
        }
    }

    @Test
    fun `竖屏 1080x2400——底栏贴底，抽屉在它上方，互不重叠且都在屏内`() {
        assertSane("竖屏", portraitWidth, portraitHeight, SessionDock.SLOT_MAX)
        val b = bar(portraitWidth, portraitHeight)
        val d = drawer(portraitWidth, portraitHeight)
        assertTrue("竖屏底栏要贴底：bottom=${b.bottom} 屏高=$portraitHeight", b.bottom >= portraitHeight - 40)
        assertTrue("竖屏抽屉要在底栏上方：${d.bottom} vs ${b.top}", d.bottom <= b.top)
        assertTrue("竖屏底栏要占满可用宽度（6 枚槽位才排得开）", b.width >= portraitWidth - 2 * 40)
    }

    @Test
    fun `横屏 2400x1080——底栏贴右侧，抽屉在它左侧，互不重叠且都在屏内`() {
        assertSane("横屏", landscapeWidth, landscapeHeight, SessionDock.SLOT_MAX)
        val b = bar(landscapeWidth, landscapeHeight)
        val d = drawer(landscapeWidth, landscapeHeight)
        assertTrue("横屏底栏要贴右：right=${b.right} 屏宽=$landscapeWidth", b.right >= landscapeWidth - 40)
        assertTrue("横屏抽屉要在底栏左侧：${d.right} vs ${b.left}", d.right <= b.left)
        assertTrue("横屏底栏是竖排的：高度 ${b.height} 必须大于宽度 ${b.width}", b.height > b.width)
    }

    @Test
    fun `槽位数变化——四枚与六枚都摆得进，且都不重叠`() {
        for (count in listOf(1, 4, 6)) {
            assertSane("竖屏·$count 枚", portraitWidth, portraitHeight, count)
            assertSane("横屏·$count 枚", landscapeWidth, landscapeHeight, count)
        }
    }

    @Test
    fun `别的屏幕尺寸也成立——判据不是只在两组数字上凑出来的`() {
        // 小屏（320dp @2 = 640×960）、平板（2048×1536 @2）、以及一个很扁的横屏。
        // 小屏竖（320×480dp）、平板横（1280×800dp）、2.75 密度的窄竖屏（393×873dp）。
        // 刻意不取「高不足 6×48dp」的极短横屏：那种屏幕物理上放不下 6 个触摸目标，
        // 任何摆放都过不了这条判据（约束写在 SessionDockLayout.slots 的注释里）。
        // 每一档都带自己的密度（640×960 是 320×480dp 的机器，密度 2；2048×1536 是 1024×768dp 的平板）。
        for ((name, w, h, d) in listOf(
            tuple4("小屏竖", 640, 960, 2.0f),
            tuple4("平板横", 2048, 1536, 2.0f),
            tuple4("窄竖屏", 1080, 2400, 2.75f),
        )) {
            assertSane("$name·六枚", w, h, SessionDock.SLOT_MAX, d)
        }
    }

    private fun tuple4(name: String, w: Int, h: Int, d: Float) = Quad(name, w, h, d)

    private data class Quad(val name: String, val w: Int, val h: Int, val d: Float)

    @Test
    fun `重叠判据是双向的——它既会说真也会说假`() {
        val a = DockRect(0, 0, 10, 10)
        assertTrue("相交的矩形必须报重叠（否则上面那些「不重叠」全是假绿）", a.overlaps(DockRect(5, 5, 15, 15)))
        assertFalse("真正分开的矩形不许报重叠", a.overlaps(DockRect(20, 20, 30, 30)))
        assertFalse("边挨着边不算重叠（否则相邻两块面板永远摆不下）", a.overlaps(DockRect(10, 0, 20, 10)))
        assertTrue("越界的矩形必须报出屏", !DockRect(-1, 0, 10, 10).inside(100, 100))
        assertTrue("屏内的矩形必须报在屏内", DockRect(0, 0, 100, 100).inside(100, 100))
    }

    @Test
    fun `抽屉最多占画面的一半多——打开面板时画面还得看得见`() {
        val b = bar(portraitWidth, portraitHeight)
        val huge = SessionDockLayout.sheet(portraitWidth, portraitHeight, density, b, 0, 4000)
        assertTrue(
            "竖屏抽屉高度 ${huge.height} 超过了画面的一半（$portraitHeight）",
            huge.height <= portraitHeight / 2 + UiPalette.px(UiPalette.DOCK_DP, density),
        )
        val wide = SessionDockLayout.sheet(landscapeWidth, landscapeHeight, density, b, 0, 4000)
        assertTrue("横屏抽屉宽度 ${wide.width} 吃掉了大半画面", wide.width <= landscapeWidth * 3 / 4)
    }

    @Test
    fun `转屏之后底栏换边，两个方向的矩形都不相同`() {
        val p = bar(portraitWidth, portraitHeight)
        val l = bar(landscapeWidth, landscapeHeight)
        assertTrue("竖屏底栏是横的", p.width > p.height)
        assertTrue("横屏底栏是竖的", l.height > l.width)
        assertFalse(
            "竖屏贴底、横屏贴右：两者的左上角不可能相同",
            p.left == l.left && p.top == l.top,
        )
    }
}
