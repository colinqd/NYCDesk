package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 浮动工具条摆放规则的单测。
 *
 * 覆盖意义：工具条「拖到哪儿就停在哪儿、下次进来还在原位、转屏后还在屏内、最小化后不跑出屏」
 * 全是纯几何，真机上只能靠手指一点点试，而这几件事恰恰最容易在横竖屏切换时失效
 * （算错就跑到屏幕外，用户再也点不到它）。这里用与实现同口径的数字直接驱动。
 */
class FloatingToolbarTest {

    private val margin = 12
    private val snap = 8
    private val barWidth = 400
    private val barHeight = 120
    // 竖屏手机的可视区（1080×2400）是默认口径：实际尺寸只影响数字，不影响规则。
    private val portraitWidth = 1080
    private val portraitHeight = 2400

    /** 松手处 → 锚点（默认「展开态」的当前锚点，只关心位置）。 */
    private fun releaseAt(
        centerX: Int,
        centerY: Int,
        boxWidth: Int = portraitWidth,
        boxHeight: Int = portraitHeight,
        current: ToolbarAnchor = ToolbarAnchor(),
        width: Int = barWidth,
        height: Int = barHeight,
    ): ToolbarAnchor = FloatingToolbar.normalize(
        centerX, centerY, width, height, boxWidth, boxHeight, margin, snap, current,
    )

    /** 锚点 → 左上角（同一套尺寸）。 */
    private fun placeAt(
        anchor: ToolbarAnchor,
        boxWidth: Int = portraitWidth,
        boxHeight: Int = portraitHeight,
        width: Int = barWidth,
        height: Int = barHeight,
    ): ToolbarPosition = FloatingToolbar.place(anchor, width, height, boxWidth, boxHeight, margin)

    // ---------- 任意位置：不再强制吸左右边 ----------

    @Test
    fun `拖到屏幕正中松手就停在正中，不吸到左右边`() {
        val anchor = releaseAt(540, 1200)
        val pos = placeAt(anchor)

        // 两个轴都回到松手处（1px 是 roundToInt 的量化），且都没有贴到任何一条边。
        assertEquals(540.0, (pos.left + barWidth / 2).toDouble(), 1.0)
        assertEquals(1200.0, (pos.top + barHeight / 2).toDouble(), 1.0)
        assertFalse("正中不该被吸到左边距", pos.left == margin)
        assertFalse("正中不该被吸到右边距", pos.left == portraitWidth - barWidth - margin)
        assertFalse("正中不该被吸到上边距", pos.top == margin)
    }

    @Test
    fun `停在左上角与右下角也是合法位置`() {
        val topLeft = placeAt(releaseAt(260, 140))
        assertEquals(260.0, (topLeft.left + barWidth / 2).toDouble(), 1.0)
        assertEquals(140.0, (topLeft.top + barHeight / 2).toDouble(), 1.0)

        val bottomRight = placeAt(releaseAt(820, 2260))
        assertEquals(820.0, (bottomRight.left + barWidth / 2).toDouble(), 1.0)
        assertEquals(2260.0, (bottomRight.top + barHeight / 2).toDouble(), 1.0)
    }

    @Test
    fun `离边缘不到 8dp 时吸到边上`() {
        // 左边缘：松手后左边距还剩 5px < 8 → 吸到 margin。
        val snappedLeft = placeAt(releaseAt(margin + barWidth / 2 + 5, 1200))
        assertEquals(margin, snappedLeft.left)

        // 右边缘：离右边距还剩 5px → 吸到最右。
        val rightFlush = portraitWidth - barWidth - margin
        val snappedRight = placeAt(
            releaseAt(rightFlush + barWidth / 2 - 5, 1200),
        )
        assertEquals(rightFlush, snappedRight.left)

        // 上边缘同理。
        assertEquals(margin, placeAt(releaseAt(540, margin + barHeight / 2 + 5)).top)
    }

    @Test
    fun `离边缘超过 8dp 就按放手的位置停（吸附不能扩大）`() {
        // 左边距 30px > 8 → 不吸，停在原处。
        val pos = placeAt(releaseAt(margin + barWidth / 2 + 30, 1200))
        assertEquals(margin + 30, pos.left)
        // 20dp 也一样：不是「靠近就吸」，只有真的到边才吸。
        assertEquals(margin + 60, placeAt(releaseAt(margin + barWidth / 2 + 60, 1200)).left)
    }

    @Test
    fun `拖到屏幕外松手时夹回可视区`() {
        val topLeft = placeAt(releaseAt(-5000, -5000))
        assertEquals(margin, topLeft.left)
        assertEquals(margin, topLeft.top)

        val bottomRight = placeAt(releaseAt(50000, 50000))
        assertEquals(portraitWidth - barWidth - margin, bottomRight.left)
        assertEquals(portraitHeight - barHeight - margin, bottomRight.top)
    }

    // ---------- 最小化 / 展开 ----------

    @Test
    fun `最小化与展开只改状态，不动位置`() {
        val expanded = releaseAt(540, 1200)
        assertFalse(expanded.collapsed)

        val collapsed = expanded.withCollapsed(true)
        assertTrue("最小化后状态必须是收起", collapsed.collapsed)
        assertEquals(expanded.xFraction, collapsed.xFraction, 1e-9)
        assertEquals(expanded.yFraction, collapsed.yFraction, 1e-9)

        val reopened = collapsed.withCollapsed(false)
        assertFalse("展开后必须回到展开态", reopened.collapsed)
        assertEquals(expanded, reopened)
    }

    @Test
    fun `收起前后的中心不跳（尺寸变了但位置不变）`() {
        val anchor = releaseAt(540, 1200).withCollapsed(true)
        // 收起态是小胶囊：44dp 高、约 90px 宽（真机量级）；展开态是 400×120。
        val pillWidth = 90
        val pillHeight = 44
        val expandedPos = placeAt(anchor)
        val pillPos = placeAt(anchor, width = pillWidth, height = pillHeight)

        assertEquals(
            "收起后中心必须还在松手处（横向）",
            (expandedPos.left + barWidth / 2).toDouble(),
            (pillPos.left + pillWidth / 2).toDouble(),
            1.0,
        )
        assertEquals(
            "收起后中心必须还在松手处（纵向）",
            (expandedPos.top + barHeight / 2).toDouble(),
            (pillPos.top + pillHeight / 2).toDouble(),
            1.0,
        )
    }

    @Test
    fun `收起状态可以持久化并原样读回`() {
        val anchor = ToolbarAnchor(0.3125, 0.44, collapsed = true)
        assertEquals(anchor, ToolbarAnchor.decode(anchor.encode()))
    }

    // ---------- 持久化 ----------

    @Test
    fun `两个轴的位置都归一化存储并原样读回`() {
        val anchor = ToolbarAnchor(0.1234, 0.6789, collapsed = false)
        val restored = ToolbarAnchor.decode(anchor.encode())
        assertEquals(anchor.xFraction, restored.xFraction, 1e-4)
        assertEquals(anchor.yFraction, restored.yFraction, 1e-4)
        assertFalse(restored.collapsed)
    }

    @Test
    fun `旧版 sticky 左右边的值仍然读得进来`() {
        // 上一版存的是 `left|right,y,0|1`：升级后位置不该跳回默认（贴右下）。
        val legacyLeft = ToolbarAnchor.decode("left,0.3125,1")
        assertEquals(0.0, legacyLeft.xFraction, 1e-9)
        assertEquals(0.3125, legacyLeft.yFraction, 1e-9)
        assertTrue(legacyLeft.collapsed)

        val legacyRight = ToolbarAnchor.decode("right,0.9200,0")
        assertEquals(1.0, legacyRight.xFraction, 1e-9)
        assertEquals(0.92, legacyRight.yFraction, 1e-9)
        assertFalse(legacyRight.collapsed)
    }

    @Test
    fun `持久化页面被改坏时逐段回落`() {
        // 完全无值：默认（右下角、展开）。
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode(null))
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode(""))
        assertEquals(ToolbarAnchor.DEFAULT, ToolbarAnchor.decode("garbage"))
        // 只有纵向那段坏了：横向与收起仍然照读，不能整条作废。
        val partialLegacy = ToolbarAnchor.decode("left,not-a-number,1")
        assertEquals(0.0, partialLegacy.xFraction, 1e-9)
        assertTrue(partialLegacy.collapsed)
        assertEquals(ToolbarAnchor.DEFAULT.yFraction, partialLegacy.yFraction, 1e-9)
        // 新版格式坏一段也一样。
        val partialCurrent = ToolbarAnchor.decode("0.25,garbage,1")
        assertEquals(0.25, partialCurrent.xFraction, 1e-9)
        assertEquals(ToolbarAnchor.DEFAULT.yFraction, partialCurrent.yFraction, 1e-9)
        assertTrue(partialCurrent.collapsed)
        // 越界值夹回 0..1（用户手改过 prefs 也不该把工具条甩到屏幕外）。
        assertEquals(1.0, ToolbarAnchor.decode("1.5,42,0").xFraction, 1e-9)
        assertEquals(1.0, ToolbarAnchor.decode("right,42,0").yFraction, 1e-9)
    }

    // ---------- 转屏 / 极端尺寸 ----------

    @Test
    fun `转屏后仍落在合法区域内`() {
        // 竖屏里把工具条拖到中间偏左偏上，转成横屏（宽高互换）后按同一锚点重排。
        val anchor = releaseAt(200, 700)
        val landscapeWidth = portraitHeight
        val landscapeHeight = portraitWidth
        val pos = placeAt(anchor, landscapeWidth, landscapeHeight)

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
        val anchor = ToolbarAnchor(0.5, 0.5, collapsed = false)
        // 比可视区宽：贴右会算出负的左边距，等于把它推出屏幕左侧。
        val wide = FloatingToolbar.place(anchor, barWidth = 1400, barHeight, 1080, 2400, margin)
        assertEquals(margin, wide.left)
        // 比可视区高（横屏展开）：顶边落在上边距，宁可压画面也不许跑到屏幕外。
        val tall = FloatingToolbar.place(anchor, barWidth, barHeight = 1200, 2400, 1080, margin)
        assertEquals(margin, tall.top)
    }

    @Test
    fun `描边是 1dp 的 30% 黑（浅底上不显脏，深底上也看得见边）`() {
        assertEquals("描边宽度按 dp 给，密度不同才不会粗细不一", 1, FloatingToolbar.STROKE_DP)
        val alpha = (FloatingToolbar.STROKE_COLOR_ARGB ushr 24) and 0xFF
        assertEquals("30% 黑：纯黑在浅色底上显脏", 0x4D, alpha)
        assertEquals("描边必须是不透明的黑，不能带色相", 0, FloatingToolbar.STROKE_COLOR_ARGB and 0xFFFFFF)
    }

    // ---------- 浮动鼠标面板：与工具条同一套归一化存储 ----------

    /**
     * 鼠标面板是**另一块**浮动控件，但位置规则必须与工具条逐条相同：
     * 拖到哪儿停哪儿、转屏后夹回屏内、收起（= 隐藏）不改位置。
     *
     * 面板比工具条小得多（三个大按钮），尺寸不同 -> 同一个锚点解出的像素位置也不同，
     * 所以这里按面板自己的尺寸再走一遍，而不是假设「工具条对了面板就一定对」。
     */
    @Test
    fun `鼠标面板转屏后仍落在合法区域内`() {
        val panelWidth = 360
        val panelHeight = 260
        val anchor = releaseAt(900, 2100, width = panelWidth, height = panelHeight)
        val landscapeWidth = portraitHeight
        val landscapeHeight = portraitWidth
        val pos = placeAt(anchor, landscapeWidth, landscapeHeight, panelWidth, panelHeight)

        assertTrue("面板横向越界：left=${pos.left}", pos.left >= margin)
        assertTrue(
            "面板右边越界：${pos.left + panelWidth} > ${landscapeWidth - margin}",
            pos.left + panelWidth <= landscapeWidth - margin,
        )
        assertTrue("面板纵向越界：top=${pos.top}", pos.top >= margin)
        assertTrue(
            "面板底边越界：${pos.top + panelHeight} > ${landscapeHeight - margin}",
            pos.top + panelHeight <= landscapeHeight - margin,
        )
    }

    /** 面板的展开/收起（显示/隐藏）与位置一起持久化，读回来原样：收起不该把位置丢掉。 */
    @Test
    fun `鼠标面板的隐藏状态与位置一起持久化`() {
        val hidden = ToolbarAnchor(0.25, 0.5, collapsed = true)
        val restored = ToolbarAnchor.decode(hidden.encode())
        assertTrue("隐藏态要读回来", restored.collapsed)
        assertEquals(0.25, restored.xFraction, 1e-4)
        assertEquals(0.5, restored.yFraction, 1e-4)
    }

    @Test
    fun `归一化值不是有限数时退回默认的右下角`() {
        val pos = FloatingToolbar.place(
            ToolbarAnchor(Double.NaN, Double.NEGATIVE_INFINITY),
            barWidth, barHeight, portraitWidth, portraitHeight, margin,
        )
        assertEquals(portraitWidth - barWidth - margin, pos.left)
        assertEquals(portraitHeight - barHeight - margin, pos.top)
    }
}
