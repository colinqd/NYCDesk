package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test
import kotlin.math.abs

/**
 * 底栏与「更多」抽屉的几何（用户点名的两组像素：竖屏 1080×2400、横屏 2400×1080）。
 *
 * 真机上能验证的只有「手指点不点得到」，而「抽屉压住底栏」「槽位被推出屏幕」「拖到屏幕中段之后
 * 抽屉开在屏幕外」是纯几何：它们错了，功能在代码里全对、用户还是点不到，排查只能靠手指在真机上
 * 一点点试。
 *
 * 2026-12-05（NYCD-156）之后底栏**不再贴死某条边**：尺寸由槽位数决定（[SessionDockLayout.bar]），
 * 位置由归一化锚点算（[FloatingToolbar.place]），于是这里按「拖动后的各种位置」各算一遍。
 *
 * 坐标一律 px；density 取 3.0（xxhdpi，1080p 安卓机最常见的一档）。
 */
class SessionDockLayoutTest {

    private val density = 3.0f

    private val portraitWidth = 1080
    private val portraitHeight = 2400
    private val landscapeWidth = 2400
    private val landscapeHeight = 1080

    private fun size(w: Int, h: Int, slots: Int = SessionDock.SLOT_MAX, d: Float = density) =
        SessionDockLayout.bar(w, h, d, slots)

    /** 底栏在 [anchor] 这个位置时占的那块矩形（与 MainActivity.placeSheet 同一条算法）。 */
    private fun placed(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor,
        slots: Int = SessionDock.SLOT_MAX,
        d: Float = density,
    ): DockRect {
        val s = size(w, h, slots, d)
        val pos = FloatingToolbar.place(anchor, s.width, s.height, w, h, UiPalette.px(UiPalette.MARGIN_DP, d))
        return DockRect(pos.left, pos.top, pos.left + s.width, pos.top + s.height)
    }

    /** 「更多」抽屉想要的内容高度（MainActivity.MORE_SHEET_HEIGHT_DP）。 */
    private val drawerHeightDp = 420

    private fun drawer(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor = ToolbarAnchor(1.0, 1.0),
        slots: Int = SessionDock.SLOT_MAX,
        d: Float = density,
    ) = SessionDockLayout.sheet(w, h, d, placed(w, h, anchor, slots, d), 0, drawerHeightDp)

    private fun minTargetPx(d: Float = density) = UiPalette.px(UiPalette.TOUCH_DP, d)

    private fun assertSane(name: String, w: Int, h: Int, anchor: ToolbarAnchor, slots: Int, d: Float = density) {
        val b = placed(w, h, anchor, slots, d)
        val drawerRect = drawer(w, h, anchor, slots, d)
        assertTrue("$name 底栏跑出屏幕：$b（屏 ${w}x$h）", b.inside(w, h))
        assertTrue("$name 抽屉跑出屏幕：$drawerRect（屏 ${w}x$h）", drawerRect.inside(w, h))
        assertFalse("$name 抽屉压在底栏上：$drawerRect vs $b", drawerRect.overlaps(b))
        assertTrue("$name 抽屉必须有面积：$drawerRect", drawerRect.width > 0 && drawerRect.height > 0)
        assertTrue("$name 底栏必须有面积：$b", b.width > 0 && b.height > 0)

        val rects = SessionDockLayout.slots(b, slots)
        assertEquals("每枚槽位一个矩形", slots, rects.size)
        for ((index, rect) in rects.withIndex()) {
            assertTrue("$name 第 $index 枚槽位不在底栏里：$rect vs $b", b.contains(rect))
            assertTrue(
                "$name 第 $index 枚槽位的触摸目标只有 ${rect.width}x${rect.height}，小于 ${minTargetPx(d)}px",
                rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
            )
            for (other in index + 1 until rects.size) {
                assertFalse(
                    "$name 第 $index 与第 $other 枚槽位重叠：$rect vs ${rects[other]}",
                    rect.overlaps(rects[other]),
                )
            }
        }
    }

    @Test
    fun `竖屏底栏尺寸只由槽位数决定——7 枚 48dp 正好塞进 360dp 宽`() {
        val b = size(portraitWidth, portraitHeight)
        assertEquals("竖屏底栏是横的：高 = 一个槽位", UiPalette.px(UiPalette.SLOT_DP, density), b.height)
        assertEquals("宽 = 槽位数 × 48dp", SessionDock.SLOT_MAX * UiPalette.px(UiPalette.SLOT_DP, density), b.width)
        assertTrue(
            "7 枚 48dp + 两侧边距必须还在 1080px（360dp）里：${b.width} vs $portraitWidth",
            b.width + 2 * UiPalette.px(UiPalette.MARGIN_DP, density) <= portraitWidth,
        )
        assertTrue("横屏底栏是竖的", size(landscapeWidth, landscapeHeight).height > size(landscapeWidth, landscapeHeight).width)
    }

    @Test
    fun `竖屏 1080x2400——默认位置贴右下，抽屉在它上方，互不重叠且都在屏内`() {
        assertSane("竖屏·默认", portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0), SessionDock.SLOT_MAX)
        val b = placed(portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0))
        val d = drawer(portraitWidth, portraitHeight)
        assertTrue("竖屏默认必须贴底：bottom=${b.bottom} 屏高=$portraitHeight", b.bottom >= portraitHeight - 40)
        assertTrue("竖屏默认必须贴右：right=${b.right} 屏宽=$portraitWidth", b.right >= portraitWidth - 40)
        assertTrue("底栏贴底时抽屉开在它上方：${d.bottom} vs ${b.top}", d.bottom <= b.top)
    }

    @Test
    fun `横屏 2400x1080——默认位置贴右侧，抽屉在它左侧，互不重叠且都在屏内`() {
        assertSane("横屏·默认", landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0), SessionDock.SLOT_MAX)
        val b = placed(landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0))
        val d = drawer(landscapeWidth, landscapeHeight)
        assertTrue("横屏默认必须贴右：right=${b.right} 屏宽=$landscapeWidth", b.right >= landscapeWidth - 40)
        assertTrue("底栏贴右时抽屉开在它左侧：${d.right} vs ${b.left}", d.right <= b.left)
    }

    @Test
    fun `底栏拖到屏幕任何一处，抽屉都开在空间大的那一侧且不压住它`() {
        // 用户 2026-12-05：「菜单栏应该可以随意拖动」——拖到哪都得能用，包括屏幕正中。
        val anchors = listOf(
            ToolbarAnchor(0.0, 0.0), ToolbarAnchor(0.5, 0.0), ToolbarAnchor(1.0, 0.0),
            ToolbarAnchor(0.0, 0.5), ToolbarAnchor(0.5, 0.5), ToolbarAnchor(1.0, 0.5),
            ToolbarAnchor(0.0, 1.0), ToolbarAnchor(0.5, 1.0), ToolbarAnchor(1.0, 1.0),
            ToolbarAnchor(0.25, 0.3), ToolbarAnchor(0.75, 0.8),
        )
        for (anchor in anchors) {
            assertSane("竖屏·$anchor", portraitWidth, portraitHeight, anchor, SessionDock.SLOT_MAX)
            assertSane("横屏·$anchor", landscapeWidth, landscapeHeight, anchor, SessionDock.SLOT_MAX)
        }
    }

    @Test
    fun `底栏拖到上半屏时抽屉改从下方开——否则抽屉会被顶出屏幕`() {
        val above = drawer(portraitWidth, portraitHeight, ToolbarAnchor(0.5, 0.0))
        val b = placed(portraitWidth, portraitHeight, ToolbarAnchor(0.5, 0.0))
        assertTrue("底栏在顶部时抽屉必须开在它下方：${above.top} vs ${b.bottom}", above.top >= b.bottom)
        val left = drawer(landscapeWidth, landscapeHeight, ToolbarAnchor(0.0, 0.5))
        val lb = placed(landscapeWidth, landscapeHeight, ToolbarAnchor(0.0, 0.5))
        assertTrue("横屏底栏贴左时抽屉必须开在它右侧：${left.left} vs ${lb.right}", left.left >= lb.right)
    }

    @Test
    fun `拖动落盘后读回仍停在松手那一点，并且转屏也还在屏内`() {
        val s = size(portraitWidth, portraitHeight)
        val margin = UiPalette.px(UiPalette.MARGIN_DP, density)
        val snap = UiPalette.px(8, density)
        // 手指在屏幕 (700, 900) 松手。7 枚 48dp 的底栏在 360dp 竖屏上横向只剩 24px 行程
        // （它本来就要占满宽度），所以**纵向**才是真正能「随意摆」的那一维 —— 断言按实际行程写。
        val anchor = FloatingToolbar.normalize(
            700, 900, s.width, s.height, portraitWidth, portraitHeight, margin, snap, ToolbarAnchor.DEFAULT,
        )
        val restored = ToolbarAnchor.decode(anchor.encode())
        assertEquals("x 必须原样读回", anchor.xFraction, restored.xFraction, 0.0001)
        assertEquals("y 必须原样读回", anchor.yFraction, restored.yFraction, 0.0001)
        val pos = FloatingToolbar.place(restored, s.width, s.height, portraitWidth, portraitHeight, margin)
        assertEquals("y 落点与松手处只差取整误差", (900 - s.height / 2).toDouble(), pos.top.toDouble(), 1.0)
        assertTrue(
            "x 必须落在它真正有的行程里：left=$pos.left 行程=[$margin, ${portraitWidth - margin - s.width}]",
            pos.left in margin..(portraitWidth - margin - s.width),
        )
        // 同一份落盘值再读一次仍然相等（SharedPreferences 只有一行字符串，坏值必须可回落）。
        assertEquals(restored, ToolbarAnchor.decode(anchor.encode()))
        // 转屏：同一份落盘值在横屏上必须仍然完整可见。
        val turned = FloatingToolbar.place(restored, s.width, s.height, landscapeWidth, landscapeHeight, margin)
        val bar = DockRect(turned.left, turned.top, turned.left + s.width, turned.top + s.height)
        // 横屏底栏是竖排的，所以这里按「横排尺寸」摆完后再验屏内 —— 只验夹取，不验形状。
        assertTrue("转屏后底栏必须仍在屏内：$bar", bar.inside(landscapeWidth, landscapeHeight))
    }

    @Test
    fun `小屏与平板都摆得进，且槽位不被推出底栏`() {
        // 小屏竖（320×480dp）、平板横（1024×768dp）、2.75 密度的窄竖屏（393×873dp）。
        // 小屏上 7 枚 ×48dp 装不下，底栏被夹到可用宽度、每枚分到 <48dp —— 这是屏幕的物理限制，
        // 判据只要求「不越界、不被推出底栏」，48dp 的真判定只对 360dp 及更宽的屏成立。
        for ((name, w, h, d) in listOf(
            tuple4("小屏竖", 640, 960, 2.0f),
            tuple4("平板横", 2048, 1536, 2.0f),
            tuple4("窄竖屏", 1080, 2400, 2.75f),
        )) {
            val b = placed(w, h, ToolbarAnchor(1.0, 1.0), SessionDock.SLOT_MAX, d)
            assertTrue("$name 底栏跑出屏幕：$b（屏 ${w}x$h）", b.inside(w, h))
            val rects = SessionDockLayout.slots(DockRect(0, 0, b.width, b.height), SessionDock.SLOT_MAX)
            for ((index, rect) in rects.withIndex()) {
                assertTrue(
                    "$name 第 $index 枚槽位被推出底栏：$rect vs $b",
                    DockRect(0, 0, b.width, b.height).contains(rect),
                )
            }
        }
        // 360dp 及更宽：每枚必须 ≥48dp（用户要求「保持可点面积」）。
        for ((w, h, d) in listOf(
            Triple(1080, 2400, 3.0f),
            Triple(1080, 2400, 2.75f),
            Triple(720, 1600, 2.0f),
        )) {
            val b = placed(w, h, ToolbarAnchor(0.5, 0.5), SessionDock.SLOT_MAX, d)
            val rects = SessionDockLayout.slots(DockRect(0, 0, b.width, b.height), SessionDock.SLOT_MAX)
            for (rect in rects) {
                assertTrue(
                    "360dp 级的屏上每枚必须 ≥48dp：${rect.width}x${rect.height} @${d}x (${w}x$h)",
                    rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
                )
            }
        }
    }

    private fun tuple4(name: String, w: Int, h: Int, d: Float) = Quad(name, w, h, d)

    private data class Quad(val name: String, val w: Int, val h: Int, val d: Float)

    @Test
    fun `紧凑按钮按可用宽度每行 2 到 3 枚，且每枚都不低于 48dp 触达`() {
        // 从抽屉真实几何推正文可用宽度：抽屉宽 − 2 × 正文内边距。
        fun contentPx(w: Int, h: Int, d: Float): Int {
            val b = placed(w, h, ToolbarAnchor(1.0, 1.0), SessionDock.SLOT_MAX, d)
            val sheet = SessionDockLayout.sheet(w, h, d, b, 0, drawerHeightDp)
            return sheet.width - 2 * UiPalette.px(CompactDockGrid.SHEET_BODY_PADDING_DP, d)
        }
        // 360dp 竖屏（1080×2400 @3）：正文 320dp → 3 枚，每枚 104dp。
        val p360 = contentPx(portraitWidth, portraitHeight, density)
        assertEquals(UiPalette.px(320, density), p360)
        assertEquals(3, CompactDockGrid.columns(p360, density))
        assertEquals(UiPalette.px(104, density), CompactDockGrid.cellWidth(p360, 3, density))
        // 320dp 小屏（640×960 @2）：正文 280dp → 2 枚，每枚 138dp。
        val p320 = contentPx(640, 960, 2f)
        assertEquals(UiPalette.px(280, 2f), p320)
        assertEquals(2, CompactDockGrid.columns(p320, 2f))
        assertEquals(UiPalette.px(138, 2f), CompactDockGrid.cellWidth(p320, 2, 2f))
        // 横屏 2400×1080 @3：可用再宽也最多 3 枚。
        val land = contentPx(landscapeWidth, landscapeHeight, density)
        assertTrue("横屏可用宽度应大于 360dp 竖屏：$land", land > p360)
        assertEquals(3, CompactDockGrid.columns(land, density))
        // 320dp / 360dp / 横屏三种真实宽度下，每行 2–3 枚的每种排法都 ≥48dp 触达。
        for ((content, d) in listOf(p320 to 2f, p360 to density, land to density)) {
            val cols = CompactDockGrid.columns(content, d)
            assertTrue("列数必须在 2..3：$cols", cols in 2..3)
            for (rowCount in 2..cols) {
                val cell = CompactDockGrid.cellWidth(content, rowCount, d)
                assertTrue(
                    "可用 ${content}px / 每行 $rowCount 枚 → 每枚 ${cell}px 低于 48dp",
                    cell >= UiPalette.px(UiPalette.TOUCH_DP, d),
                )
            }
        }
        // 尚未量到宽度时取 3；极窄也不退化成一行 1 枚。
        assertEquals(3, CompactDockGrid.columns(0, density))
        assertEquals(2, CompactDockGrid.columns(UiPalette.px(120, density), density))
    }

    @Test
    fun `紧凑行均分——显示与输入 5 行 3 列排 3+2，远端 4 行排 2+2`() {
        assertEquals(listOf(3, 2), CompactDockGrid.rowSizes(5, 3))
        assertEquals(listOf(2, 2), CompactDockGrid.rowSizes(4, 3))
        assertEquals(listOf(2, 2, 1), CompactDockGrid.rowSizes(5, 2))
        assertEquals(listOf(3), CompactDockGrid.rowSizes(3, 3))
        assertEquals(listOf(2), CompactDockGrid.rowSizes(2, 3))
        assertEquals(emptyList<Int>(), CompactDockGrid.rowSizes(0, 3))
        // 与抽屉真实行数对得上（360dp 竖屏 3 列）：显示 5、输入 6（NYCD-485 加滚轮条）、远端 4。
        val rows = SessionDock.rows().filter { it.layout == SessionDock.RowLayout.COMPACT }
        val viewCount = rows.count { it.group == SessionDock.GROUP_VIEW }
        assertEquals("显示组应有 5 枚紧凑按钮", 5, viewCount)
        assertEquals(listOf(3, 2), CompactDockGrid.rowSizes(viewCount, 3))
        val inputCount = rows.count { it.group == SessionDock.GROUP_INPUT }
        assertEquals("输入组应有 6 枚紧凑按钮", 6, inputCount)
        assertEquals(listOf(3, 3), CompactDockGrid.rowSizes(inputCount, 3))
        val remote = rows.count { it.group == SessionDock.GROUP_REMOTE }
        assertEquals("远端组应有 4 枚紧凑按钮", 4, remote)
        assertEquals(listOf(2, 2), CompactDockGrid.rowSizes(remote, 3))
    }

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
        val b = placed(portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0))
        val huge = SessionDockLayout.sheet(
            portraitWidth, portraitHeight, density, b, 0, 4000,
        )
        assertTrue(
            "竖屏抽屉高度 ${huge.height} 超过了画面的一半（$portraitHeight）",
            huge.height <= portraitHeight / 2 + UiPalette.px(UiPalette.DOCK_DP, density),
        )
        val wide = SessionDockLayout.sheet(
            landscapeWidth, landscapeHeight, density,
            placed(landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0)), 0, 4000,
        )
        assertTrue("横屏抽屉宽度 ${wide.width} 吃掉了大半画面", wide.width <= landscapeWidth * 3 / 4)
    }

    @Test
    fun `转屏之后底栏换形状，两个方向的矩形都不相同`() {
        val p = size(portraitWidth, portraitHeight)
        val l = size(landscapeWidth, landscapeHeight)
        assertTrue("竖屏底栏是横的", p.width > p.height)
        assertTrue("横屏底栏是竖的", l.height > l.width)
        assertTrue("竖屏底栏要矮于横屏底栏（厚度只占一个槽位）", p.height < l.height)
        assertTrue("两种方向的尺寸不可能相同", !(abs(p.width - l.width) < 1 && abs(p.height - l.height) < 1))
    }
}
