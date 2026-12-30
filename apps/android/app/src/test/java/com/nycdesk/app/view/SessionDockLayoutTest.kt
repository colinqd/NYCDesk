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
 * 2026-12-05（NYCD-156）之后底栏**不再贴死某条边**：尺寸由形状决定（[SessionDockLayout.bar]），
 * 位置由归一化锚点算（[FloatingToolbar.place]），于是这里按「拖动后的各种位置」各算一遍。
 *
 * 2026-12-30（NYCD-486）：底栏变两行可折叠 —— 第一行 7 枚槽位，第二行 5 枚快捷动作（居中 48dp 格），
 * 端头 32dp 折叠钮（[SessionDockLayout.collapse]）；收起后 [SessionDockLayout.bar] 回到单行，
 * 抽屉按 [SessionDockLayout.footprint]（底栏 + 折叠钮）避让。
 *
 * 坐标一律 px；density 取 3.0（xxhdpi，1080p 安卓机最常见的一档）。
 */
class SessionDockLayoutTest {

    private val density = 3.0f

    private val portraitWidth = 1080
    private val portraitHeight = 2400
    private val landscapeWidth = 2400
    private val landscapeHeight = 1080

    private val expanded = DockShape(SessionDock.SLOT_MAX, SessionDock.QUICK_MAX, expanded = true)
    private val folded = expanded.copy(expanded = false)

    private fun size(w: Int, h: Int, shape: DockShape = expanded, d: Float = density) =
        SessionDockLayout.bar(w, h, d, shape)

    /** 底栏在 [anchor] 这个位置时占的那块矩形（与 MainActivity.placeSheet 同一条算法）。 */
    private fun placed(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor,
        shape: DockShape = expanded,
        d: Float = density,
    ): DockRect {
        val s = size(w, h, shape, d)
        val pos = FloatingToolbar.place(anchor, s.width, s.height, w, h, UiPalette.px(UiPalette.MARGIN_DP, d))
        return DockRect(pos.left, pos.top, pos.left + s.width, pos.top + s.height)
    }

    private fun collapseOf(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor,
        shape: DockShape = expanded,
        d: Float = density,
    ): DockRect = SessionDockLayout.collapse(w, h, d, placed(w, h, anchor, shape, d), shape)

    private fun obstacle(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor,
        shape: DockShape = expanded,
        d: Float = density,
    ): DockRect = SessionDockLayout.footprint(placed(w, h, anchor, shape, d), collapseOf(w, h, anchor, shape, d))

    /** 「更多」抽屉想要的内容高度（MainActivity.MORE_SHEET_HEIGHT_DP）。 */
    private val drawerHeightDp = 420

    private fun drawer(
        w: Int,
        h: Int,
        anchor: ToolbarAnchor = ToolbarAnchor(1.0, 1.0),
        shape: DockShape = expanded,
        d: Float = density,
    ) = SessionDockLayout.sheet(w, h, d, obstacle(w, h, anchor, shape, d), 0, drawerHeightDp)

    private fun minTargetPx(d: Float = density) = UiPalette.px(UiPalette.TOUCH_DP, d)

    private fun controlPx(d: Float = density) = UiPalette.px(UiPalette.CONTROL_DP, d)

    private fun assertSane(name: String, w: Int, h: Int, anchor: ToolbarAnchor, shape: DockShape) {
        val d = density
        val b = placed(w, h, anchor, shape, d)
        val collapse = collapseOf(w, h, anchor, shape, d)
        val footprint = SessionDockLayout.footprint(b, collapse)
        val drawerRect = drawer(w, h, anchor, shape, d)
        assertTrue("$name 底栏跑出屏幕：$b（屏 ${w}x$h）", b.inside(w, h))
        assertTrue("$name 折叠钮跑出屏幕：$collapse（屏 ${w}x$h）", collapse.inside(w, h))
        assertTrue("$name 抽屉跑出屏幕：$drawerRect（屏 ${w}x$h）", drawerRect.inside(w, h))
        assertFalse("$name 抽屉压在底栏上：$drawerRect vs $b", drawerRect.overlaps(b))
        assertFalse("$name 抽屉压在折叠钮上：$drawerRect vs $collapse", drawerRect.overlaps(collapse))
        assertFalse("$name 抽屉压在底栏整体上：$drawerRect vs $footprint", drawerRect.overlaps(footprint))
        assertTrue("$name 抽屉必须有面积：$drawerRect", drawerRect.width > 0 && drawerRect.height > 0)
        assertTrue("$name 底栏必须有面积：$b", b.width > 0 && b.height > 0)
        assertTrue(
            "$name 折叠钮 ${collapse.width}x${collapse.height} 小于 ${controlPx(d)}px",
            collapse.width >= controlPx(d) && collapse.height >= controlPx(d),
        )
        if (shape.rows >= 2) {
            assertTrue("$name 展开时折叠钮在底栏内：$collapse vs $b", b.contains(collapse))
        } else {
            assertFalse("$name 收起后折叠钮不占槽位格：$collapse vs $b", collapse.overlaps(b))
        }

        val rects = SessionDockLayout.slots(b, shape)
        assertEquals("每枚槽位一个矩形", shape.slots, rects.size)
        for ((index, rect) in rects.withIndex()) {
            assertTrue("$name 第 $index 枚槽位不在底栏里：$rect vs $b", b.contains(rect))
            assertFalse("$name 第 $index 枚槽位被折叠钮压住：$rect vs $collapse", rect.overlaps(collapse))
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

        val quick = SessionDockLayout.quickActions(b, shape, d)
        assertEquals(
            "$name 第二行快捷动作个数（收起时为 0）",
            if (shape.rows >= 2) shape.quickActions else 0,
            quick.size,
        )
        for ((index, rect) in quick.withIndex()) {
            assertTrue("$name 第 $index 枚快捷动作不在底栏里：$rect vs $b", b.contains(rect))
            assertFalse("$name 第 $index 枚快捷动作被折叠钮压住：$rect vs $collapse", rect.overlaps(collapse))
            assertTrue(
                "$name 第 $index 枚快捷动作只有 ${rect.width}x${rect.height}，小于 ${minTargetPx(d)}px",
                rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
            )
            for ((slotIndex, slot) in rects.withIndex()) {
                assertFalse(
                    "$name 第 $index 枚快捷动作压住第 $slotIndex 枚槽位：$rect vs $slot",
                    rect.overlaps(slot),
                )
            }
            for (other in index + 1 until quick.size) {
                assertFalse(
                    "$name 第 $index 与第 $other 枚快捷动作重叠：$rect vs ${quick[other]}",
                    rect.overlaps(quick[other]),
                )
            }
        }
    }

    @Test
    fun `竖屏底栏尺寸——展开两行 336×96dp，折叠回到单行 336×48dp`() {
        val open = size(portraitWidth, portraitHeight)
        val closed = size(portraitWidth, portraitHeight, folded)
        val slot = UiPalette.px(UiPalette.SLOT_DP, density)
        assertEquals("展开两行：高 = 2 × 48dp", 2 * slot, open.height)
        assertEquals("宽 = 7 × 48dp", SessionDock.SLOT_MAX * slot, open.width)
        assertEquals("折叠回单行：高 = 48dp", slot, closed.height)
        assertEquals("折叠宽不变", open.width, closed.width)
        assertTrue(
            "7 枚 48dp + 两侧边距必须还在 1080px（360dp）里：${open.width} vs $portraitWidth",
            open.width + 2 * UiPalette.px(UiPalette.MARGIN_DP, density) <= portraitWidth,
        )
    }

    @Test
    fun `横屏底栏尺寸——展开两列 96×336dp，折叠回到单列 48×336dp`() {
        val open = size(landscapeWidth, landscapeHeight)
        val closed = size(landscapeWidth, landscapeHeight, folded)
        val slot = UiPalette.px(UiPalette.SLOT_DP, density)
        assertEquals("展开两列：宽 = 2 × 48dp", 2 * slot, open.width)
        assertEquals("高 = 7 × 48dp", SessionDock.SLOT_MAX * slot, open.height)
        assertEquals("折叠回单列：宽 = 48dp", slot, closed.width)
        assertEquals("折叠高不变", open.height, closed.height)
        assertTrue("横屏展开底栏是竖的", open.height > open.width)
        assertTrue("横屏折叠底栏也是竖的", closed.height > closed.width)
    }

    @Test
    fun `竖屏展开——第一行 7 枚、第二行 5 枚居中 48dp，折叠钮 32dp 不抢格`() {
        val b = size(portraitWidth, portraitHeight)
        val slots = SessionDockLayout.slots(b, expanded)
        val quick = SessionDockLayout.quickActions(b, expanded, density)
        val collapse = SessionDockLayout.collapse(portraitWidth, portraitHeight, density, b, expanded)
        val slot = UiPalette.px(UiPalette.SLOT_DP, density)
        assertEquals("第一行仍是 7 枚", 7, slots.size)
        assertEquals("第二行 5 枚", 5, quick.size)
        for (rect in slots) {
            assertEquals("第一行每枚宽 48dp", slot, rect.width)
            assertEquals("第一行每枚高 48dp", slot, rect.height)
            assertEquals("第一行贴底栏顶边", b.top, rect.top)
        }
        for ((index, rect) in quick.withIndex()) {
            assertEquals("第二行每枚宽 48dp", slot, rect.width)
            assertEquals("第二行每枚高 48dp", slot, rect.height)
            assertEquals("第二行在第一行下方", b.top + slot, rect.top)
            assertEquals(
                "5 枚整体居中（第 $index 枚）",
                b.left + (b.width - 5 * slot) / 2 + index * slot,
                rect.left,
            )
        }
        assertEquals("折叠钮 32dp 宽", controlPx(), collapse.width)
        assertEquals("折叠钮 32dp 高", controlPx(), collapse.height)
        assertEquals("折叠钮贴第二行右端", b.right, collapse.right)
        assertEquals("折叠钮在第二行垂直居中", b.top + slot + (slot - controlPx()) / 2, collapse.top)
        for (rect in slots + quick) {
            assertFalse("折叠钮不压任何槽位/快捷动作：$collapse vs $rect", collapse.overlaps(rect))
        }
        assertTrue("折叠钮在底栏内", b.contains(collapse))
    }

    @Test
    fun `横屏展开——第一列 7 枚、第二列 5 枚居中 48dp，折叠钮 32dp 不抢格`() {
        val b = size(landscapeWidth, landscapeHeight)
        val slots = SessionDockLayout.slots(b, expanded)
        val quick = SessionDockLayout.quickActions(b, expanded, density)
        val collapse = SessionDockLayout.collapse(landscapeWidth, landscapeHeight, density, b, expanded)
        val slot = UiPalette.px(UiPalette.SLOT_DP, density)
        assertEquals(7, slots.size)
        assertEquals(5, quick.size)
        for (rect in slots) {
            assertEquals("第一列每枚宽 48dp", slot, rect.width)
            assertEquals("第一列每枚高 48dp", slot, rect.height)
            assertEquals("第一列贴底栏左边", b.left, rect.left)
        }
        for ((index, rect) in quick.withIndex()) {
            assertEquals("第二列每枚宽 48dp", slot, rect.width)
            assertEquals("第二列每枚高 48dp", slot, rect.height)
            assertEquals("第二列在第一列右侧", b.left + slot, rect.left)
            assertEquals(
                "5 枚整体居中（第 $index 枚）",
                b.top + (b.height - 5 * slot) / 2 + index * slot,
                rect.top,
            )
        }
        assertEquals("折叠钮 32dp 宽", controlPx(), collapse.width)
        assertEquals("折叠钮 32dp 高", controlPx(), collapse.height)
        assertEquals("折叠钮贴第二列底端", b.bottom, collapse.bottom)
        assertEquals("折叠钮在第二列水平居中", b.left + slot + (slot - controlPx()) / 2, collapse.left)
        for (rect in slots + quick) {
            assertFalse("折叠钮不压任何槽位/快捷动作：$collapse vs $rect", collapse.overlaps(rect))
        }
        assertTrue("折叠钮在底栏内", b.contains(collapse))
    }

    @Test
    fun `折叠后底栏回到单行尺寸，折叠钮贴底栏角，抽屉跟着避让`() {
        val anchor = ToolbarAnchor(1.0, 1.0)
        val b = placed(portraitWidth, portraitHeight, anchor, folded)
        val collapse = collapseOf(portraitWidth, portraitHeight, anchor, folded)
        assertEquals("折叠后底栏高 48dp（单行）", UiPalette.px(UiPalette.SLOT_DP, density), b.height)
        assertFalse("折叠钮不压槽位条", collapse.overlaps(b))
        assertTrue("折叠钮仍在屏内", collapse.inside(portraitWidth, portraitHeight))
        assertTrue(
            "折叠钮不小于 32dp",
            collapse.width >= controlPx() && collapse.height >= controlPx(),
        )
        val openDrawer = drawer(portraitWidth, portraitHeight, anchor, expanded)
        val closedDrawer = drawer(portraitWidth, portraitHeight, anchor, folded)
        assertFalse("抽屉不压底栏", closedDrawer.overlaps(b))
        assertFalse("抽屉不压折叠钮", closedDrawer.overlaps(collapse))
        assertTrue(
            "折叠后抽屉底边在折叠钮上方：${closedDrawer.bottom} vs ${collapse.top}",
            closedDrawer.bottom <= collapse.top,
        )
        assertTrue(
            "底栏变矮后抽屉可用高度跟着变：${closedDrawer.height} vs ${openDrawer.height}",
            closedDrawer.height >= openDrawer.height,
        )
        assertTrue(
            "展开时抽屉在底栏上方：${openDrawer.bottom} vs ${b.top}",
            openDrawer.bottom <= placed(portraitWidth, portraitHeight, anchor, expanded).top,
        )
    }

    @Test
    fun `竖屏 1080x2400——默认位置贴右下，抽屉在它上方，互不重叠且都在屏内`() {
        assertSane("竖屏·默认", portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0), expanded)
        assertSane("竖屏·默认·折叠", portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0), folded)
        val b = placed(portraitWidth, portraitHeight, ToolbarAnchor(1.0, 1.0))
        val d = drawer(portraitWidth, portraitHeight)
        assertTrue("竖屏默认必须贴底：bottom=${b.bottom} 屏高=$portraitHeight", b.bottom >= portraitHeight - 40)
        assertTrue("竖屏默认必须贴右：right=${b.right} 屏宽=$portraitWidth", b.right >= portraitWidth - 40)
        assertTrue("底栏贴底时抽屉开在它上方：${d.bottom} vs ${b.top}", d.bottom <= b.top)
    }

    @Test
    fun `横屏 2400x1080——默认位置贴右侧，抽屉在它左侧，互不重叠且都在屏内`() {
        assertSane("横屏·默认", landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0), expanded)
        assertSane("横屏·默认·折叠", landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0), folded)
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
            for (shape in listOf(expanded, folded)) {
                val tag = if (shape.expanded) "展开" else "折叠"
                assertSane("竖屏·$tag·$anchor", portraitWidth, portraitHeight, anchor, shape)
                assertSane("横屏·$tag·$anchor", landscapeWidth, landscapeHeight, anchor, shape)
            }
        }
    }

    @Test
    fun `底栏拖到上半屏时抽屉改从下方开——否则抽屉会被顶出屏幕`() {
        for (shape in listOf(expanded, folded)) {
            val above = drawer(portraitWidth, portraitHeight, ToolbarAnchor(0.5, 0.0), shape)
            val b = placed(portraitWidth, portraitHeight, ToolbarAnchor(0.5, 0.0), shape)
            val collapse = collapseOf(portraitWidth, portraitHeight, ToolbarAnchor(0.5, 0.0), shape)
            val bottom = maxOf(b.bottom, collapse.bottom)
            assertTrue("底栏在顶部时抽屉必须开在它下方：${above.top} vs $bottom", above.top >= bottom)
            val left = drawer(landscapeWidth, landscapeHeight, ToolbarAnchor(0.0, 0.5), shape)
            val lb = placed(landscapeWidth, landscapeHeight, ToolbarAnchor(0.0, 0.5), shape)
            val lc = collapseOf(landscapeWidth, landscapeHeight, ToolbarAnchor(0.0, 0.5), shape)
            val right = maxOf(lb.right, lc.right)
            assertTrue("横屏底栏贴左时抽屉必须开在它右侧：${left.left} vs $right", left.left >= right)
        }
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
    fun `小屏与平板都摆得进，且槽位与快捷动作不被推出底栏`() {
        // 小屏竖（320×480dp）、平板横（1024×768dp）、2.75 密度的窄竖屏（393×873dp）。
        // 小屏上 7 枚 ×48dp 装不下，底栏被夹到可用宽度、每枚分到 <48dp —— 这是屏幕的物理限制，
        // 判据只要求「不越界、不被推出底栏」，48dp 的真判定只对 360dp 及更宽的屏成立。
        for ((name, w, h, d) in listOf(
            tuple4("小屏竖", 640, 960, 2.0f),
            tuple4("平板横", 2048, 1536, 2.0f),
            tuple4("窄竖屏", 1080, 2400, 2.75f),
        )) {
            for (shape in listOf(expanded, folded)) {
                val tag = if (shape.expanded) "展开" else "折叠"
                val b = placed(w, h, ToolbarAnchor(1.0, 1.0), shape, d)
                assertTrue("$name·$tag 底栏跑出屏幕：$b（屏 ${w}x$h）", b.inside(w, h))
                val local = DockRect(0, 0, b.width, b.height)
                for ((index, rect) in SessionDockLayout.slots(local, shape).withIndex()) {
                    assertTrue("$name·$tag 第 $index 枚槽位被推出底栏：$rect vs $b", local.contains(rect))
                }
                for ((index, rect) in SessionDockLayout.quickActions(local, shape, d).withIndex()) {
                    assertTrue("$name·$tag 第 $index 枚快捷动作被推出底栏：$rect vs $b", local.contains(rect))
                }
                val collapse = SessionDockLayout.collapse(w, h, d, b, shape)
                assertTrue("$name·$tag 折叠钮跑出屏幕：$collapse", collapse.inside(w, h))
                if (!shape.expanded) {
                    assertFalse("$name·$tag 折叠钮不压槽位条", collapse.overlaps(b))
                }
            }
        }
        // 360dp 及更宽：每枚槽位与快捷动作必须 ≥48dp，折叠钮 ≥32dp（用户要求「保持可点面积」）。
        for ((w, h, d) in listOf(
            Triple(1080, 2400, 3.0f),
            Triple(1080, 2400, 2.75f),
            Triple(720, 1600, 2.0f),
        )) {
            for (shape in listOf(expanded, folded)) {
                val b = placed(w, h, ToolbarAnchor(0.5, 0.5), shape, d)
                val local = DockRect(0, 0, b.width, b.height)
                for (rect in SessionDockLayout.slots(local, shape)) {
                    assertTrue(
                        "360dp 级的屏上每枚槽位必须 ≥48dp：${rect.width}x${rect.height} @${d}x (${w}x$h)",
                        rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
                    )
                }
                for (rect in SessionDockLayout.quickActions(local, shape, d)) {
                    assertTrue(
                        "360dp 级的屏上每枚快捷动作必须 ≥48dp：${rect.width}x${rect.height} @${d}x (${w}x$h)",
                        rect.width >= minTargetPx(d) && rect.height >= minTargetPx(d),
                    )
                }
                val collapse = SessionDockLayout.collapse(w, h, d, b, shape)
                assertTrue(
                    "折叠钮必须 ≥32dp：${collapse.width}x${collapse.height} @${d}x (${w}x$h)",
                    collapse.width >= controlPx(d) && collapse.height >= controlPx(d),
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
            val b = placed(w, h, ToolbarAnchor(1.0, 1.0), expanded, d)
            val footprint = SessionDockLayout.footprint(
                b,
                SessionDockLayout.collapse(w, h, d, b, expanded),
            )
            val sheet = SessionDockLayout.sheet(w, h, d, footprint, 0, drawerHeightDp)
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
        val footprint = SessionDockLayout.footprint(
            b,
            SessionDockLayout.collapse(portraitWidth, portraitHeight, density, b, expanded),
        )
        val huge = SessionDockLayout.sheet(
            portraitWidth, portraitHeight, density, footprint, 0, 4000,
        )
        assertTrue(
            "竖屏抽屉高度 ${huge.height} 超过了画面的一半（$portraitHeight）",
            huge.height <= portraitHeight / 2 + UiPalette.px(UiPalette.DOCK_DP, density),
        )
        val lb = placed(landscapeWidth, landscapeHeight, ToolbarAnchor(1.0, 1.0))
        val lfootprint = SessionDockLayout.footprint(
            lb,
            SessionDockLayout.collapse(landscapeWidth, landscapeHeight, density, lb, expanded),
        )
        val wide = SessionDockLayout.sheet(
            landscapeWidth, landscapeHeight, density, lfootprint, 0, 4000,
        )
        assertTrue("横屏抽屉宽度 ${wide.width} 吃掉了大半画面", wide.width <= landscapeWidth * 3 / 4)
    }

    @Test
    fun `转屏之后底栏换形状，两个方向的矩形都不相同`() {
        val p = size(portraitWidth, portraitHeight)
        val l = size(landscapeWidth, landscapeHeight)
        assertTrue("竖屏底栏是横的", p.width > p.height)
        assertTrue("横屏底栏是竖的", l.height > l.width)
        assertTrue("竖屏底栏要矮于横屏底栏（厚度按行数算）", p.height < l.height)
        assertTrue("两种方向的尺寸不可能相同", !(abs(p.width - l.width) < 1 && abs(p.height - l.height) < 1))
        val pf = size(portraitWidth, portraitHeight, folded)
        val lf = size(landscapeWidth, landscapeHeight, folded)
        assertTrue("折叠后竖屏是单行", pf.width > pf.height && pf.height == UiPalette.px(UiPalette.DOCK_DP, density))
        assertTrue("折叠后横屏是单列", lf.height > lf.width && lf.width == UiPalette.px(UiPalette.DOCK_DP, density))
    }

    @Test
    fun `DockShape 没有快捷动作或折叠时只有一行——SLOT_MAX 不被撑大`() {
        assertEquals(2, expanded.rows)
        assertEquals(1, folded.rows)
        val noQuick = DockShape(SessionDock.SLOT_MAX, 0, expanded = true)
        assertEquals("没有快捷动作就没有第二行", 1, noQuick.rows)
        val b = size(portraitWidth, portraitHeight, noQuick)
        assertEquals(UiPalette.px(UiPalette.DOCK_DP, density), b.height)
        assertEquals(emptyList<DockRect>(), SessionDockLayout.quickActions(b, noQuick, density))
        assertEquals("SLOT_MAX 仍是 7，第二行走 QUICK_MAX", 7, SessionDock.SLOT_MAX)
        assertEquals(5, SessionDock.QUICK_MAX)
        assertTrue("QUICK_MAX 不是 SLOT_MAX", SessionDock.QUICK_MAX != SessionDock.SLOT_MAX)
    }
}
