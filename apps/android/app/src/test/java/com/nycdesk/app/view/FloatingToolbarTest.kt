package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 浮动工具条摆放规则的单测。
 *
 * 覆盖意义：工具条「拖到哪儿、松手吸哪边、下次进来还在原位、转屏后还在屏内」全是纯几何，
 * 真机上只能靠手指一点点试，而这几件事恰恰最容易在横竖屏切换时失效（算错就跑到屏幕外，
 * 用户再也点不到它）。这里用与实现同口径的数字直接驱动。
 */
class FloatingToolbarTest {

    private val margin = 12
    private val barWidth = 400
    private val barHeight = 120
    // 竖屏手机的可视区（1080×2400）是默认口径：实际尺寸只影响数字，不影响规则。
    private val portraitWidth = 1080
    private val portraitHeight = 2400

    /** 中心行程：两端各留边距与半个工具条高。与 FloatingToolbar 内部同一口径。 */
    private fun centerLow(boxHeight: Int) = margin + barHeight / 2
    private fun centerHigh(boxHeight: Int) = boxHeight - margin - barHeight / 2

    @Test
    fun `松手在右半边吸到右边缘，纵向落在松手处`() {
        val releaseCenterX = 800
        val releaseCenterY = 1000
        val anchor = FloatingToolbar.snapToEdge(
            releaseCenterX, releaseCenterY, barHeight,
            portraitWidth, portraitHeight, margin, ToolbarAnchor(),
        )
        assertEquals(ToolbarSide.RIGHT, anchor.side)

        val pos = FloatingToolbar.place(
            anchor, barWidth, barHeight, portraitWidth, portraitHeight, margin,
        )
        // 吸附只把横向拉到边缘：纵向必须回到松手那一点（差 1px 以内是 roundToInt 的量化）。
        assertEquals(portraitWidth - barWidth - margin, pos.left)
        assertEquals(releaseCenterY.toDouble(), (pos.top + barHeight / 2).toDouble(), 1.0)
    }

    @Test
    fun `松手在左半边吸到左边缘`() {
        val anchor = FloatingToolbar.snapToEdge(
            100, 1000, barHeight,
            portraitWidth, portraitHeight, margin, ToolbarAnchor(side = ToolbarSide.RIGHT),
        )
        assertEquals(ToolbarSide.LEFT, anchor.side)
        assertEquals(
            margin,
            FloatingToolbar.place(anchor, barWidth, barHeight, portraitWidth, portraitHeight, margin).left,
        )
    }

    @Test
    fun `拖到最上或最下时停在边距上`() {
        val top = FloatingToolbar.snapToEdge(
            800, -500, barHeight, portraitWidth, portraitHeight, margin, ToolbarAnchor(),
        )
        assertEquals(0.0, top.centerFraction, 1e-9)
        assertEquals(
            margin,
            FloatingToolbar.place(top, barWidth, barHeight, portraitWidth, portraitHeight, margin).top,
        )

        val bottom = FloatingToolbar.snapToEdge(
            800, portraitHeight + 500, barHeight, portraitWidth, portraitHeight, margin, ToolbarAnchor(),
        )
        assertEquals(1.0, bottom.centerFraction, 1e-9)
        assertEquals(
            portraitHeight - barHeight - margin,
            FloatingToolbar.place(bottom, barWidth, barHeight, portraitWidth, portraitHeight, margin).top,
        )
    }

    @Test
    fun `拖动只改位置，不改用户的收起选择`() {
        val collapsed = ToolbarAnchor(ToolbarSide.RIGHT, 0.5, collapsed = true)
        val moved = FloatingToolbar.snapToEdge(
            100, 300, barHeight, portraitWidth, portraitHeight, margin, collapsed,
        )
        assertTrue("拖动不该把收起的工具条展开", moved.collapsed)
        val expanded = ToolbarAnchor(ToolbarSide.RIGHT, 0.5, collapsed = false)
        assertTrue(
            "拖动也不该把展开的工具条收起",
            !FloatingToolbar.snapToEdge(900, 300, barHeight, portraitWidth, portraitHeight, margin, expanded).collapsed,
        )
    }

    @Test
    fun `位置可以持久化并原样读回`() {
        val anchor = ToolbarAnchor(ToolbarSide.LEFT, 0.3125, collapsed = true)
        val restored = ToolbarAnchor.decode(anchor.encode())
        assertEquals(anchor.side, restored.side)
        assertEquals(anchor.centerFraction, restored.centerFraction, 1e-4)
        assertEquals(anchor.collapsed, restored.collapsed)
    }

    @Test
    fun `持久化页面被改坏时逐段回落`() {
        // 完全无值：默认（右、贴底、展开）。
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode(null))
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode(""))
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode("garbage"))
        // 只有纵向那段坏了：左右与收起仍然照读，不能整条作废。
        val partial = ToolbarAnchor.decode("left,not-a-number,1")
        assertEquals(ToolbarSide.LEFT, partial.side)
        assertTrue(partial.collapsed)
        assertEquals(ToolbarAnchor.DEFAULT.centerFraction, partial.centerFraction, 1e-9)
        // 越界的归一化值夹回 0..1（用户手改过 prefs 也不该把工具条甩到屏幕外）。
        assertEquals(1.0, ToolbarAnchor.decode("right,42,0").centerFraction, 1e-9)
    }

    @Test
    fun `转屏后仍落在合法区域内`() {
        // 竖屏里把工具条拖到中间偏左，转成横屏（宽高互换）后按同一锚点重排。
        val anchor = FloatingToolbar.snapToEdge(
            200, 1200, barHeight, portraitWidth, portraitHeight, margin, ToolbarAnchor(),
        )
        val landscapeWidth = portraitHeight
        val landscapeHeight = portraitWidth
        val pos = FloatingToolbar.place(
            anchor, barWidth, barHeight, landscapeWidth, landscapeHeight, margin,
        )
        assertTrue(
            "转屏后横向越界：left=${pos.left}",
            pos.left >= margin && pos.left + barWidth <= landscapeWidth - margin,
        )
        assertTrue(
            "转屏后纵向越界：top=${pos.top}",
            pos.top >= margin && pos.top + barHeight <= landscapeHeight - margin,
        )
    }

    @Test
    fun `工具条比可视区还宽或还高时退回边距`() {
        val anchor = ToolbarAnchor(ToolbarSide.RIGHT, 0.5, collapsed = false)
        // 比可视区宽：贴右会算出负的左边距，等于把它推出屏幕左侧。
        val wide = FloatingToolbar.place(anchor, barWidth = 1400, barHeight, 1080, 2400, margin)
        assertEquals(margin, wide.left)
        // 比可视区高（横屏展开）：顶边落在上边距，宁可压画面也不许跑到屏幕外。
        val tall = FloatingToolbar.place(anchor, barWidth, barHeight = 1200, 2400, 1080, margin)
        assertEquals(margin, tall.top)
    }
}
