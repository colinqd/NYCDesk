package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 面板配色的对比度单测：用户那句「太暗、分不清边界」在这里被翻译成 WCAG 的两个数。
 *
 * 断言的数字都是**算出来的**（sRGB 解伽马后的相对亮度比），报告里报的也是同一组数；
 * 背景覆盖「白色远端」与「纯黑区域」两种极端，因为面板是半透明的，两种背景会得到不同结果。
 */
class MousePanelPaletteTest {

    private val white = 0xFFFFFFFF.toInt()
    private val black = 0xFF000000.toInt()

    private fun pct(value: Double): String = String.format(java.util.Locale.US, "%.2f:1", value)

    // ---------------- 文字 ----------------

    @Test
    fun labelsOnBothHalvesMeetTheTextCriterion() {
        // 标签画在两瓣上（实色），所以与背景无关。
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LABEL_ARGB, MousePanelPalette.LOBE_ARGB)
        assertTrue("标签 vs 瓣底 = ${pct(ratio)}，要求 ≥ 4.5", ratio >= MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun arrowIconsOnTheChannelMeetTheTextCriterion() {
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LABEL_ARGB, MousePanelPalette.CHANNEL_ARGB)
        assertTrue("图标 vs 中缝底 = ${pct(ratio)}，要求 ≥ 4.5", ratio >= MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun latchedInkOnTheStateColourMeetsTheTextCriterion() {
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LATCH_INK_ARGB, MousePanelPalette.LATCH_ARGB)
        assertTrue("锁存态深墨 vs 状态蓝 = ${pct(ratio)}，要求 ≥ 4.5", ratio >= MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun lightLabelsOnTheStateColourWouldFail() {
        // 这条钉住的是「为什么锁存要换字色」：浅字压在状态蓝上过不了 4.5，
        // 谁把状态色调浅或把字色改回去，这里会立刻告诉他为什么不行。
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LABEL_ARGB, MousePanelPalette.LATCH_ARGB)
        assertTrue("浅字 vs 状态蓝 = ${pct(ratio)}，本来就不足 4.5", ratio < MousePanelPalette.TEXT_MIN_RATIO)
    }

    @Test
    fun labelsStayReadableEvenOverTheTranslucentBody() {
        // 机身是 88% 半透明：即便有文字落在机身上（现在没有，但别让后来者踩），
        // 压在白色远端或纯黑上都还得够 4.5。
        for (backdrop in MousePanelPalette.BACKDROPS) {
            val ratio = MousePanelPalette.contrastOn(MousePanelPalette.LABEL_ARGB, MousePanelPalette.BODY_ARGB, backdrop)
            assertTrue("机身(88%)压在 $backdrop 上时标签 = ${pct(ratio)}", ratio >= MousePanelPalette.TEXT_MIN_RATIO)
        }
    }

    // ---------------- 边界 ----------------

    @Test
    fun separatorsMeetTheBoundaryCriterionOnBothHalves() {
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.SEPARATOR_ARGB, MousePanelPalette.LOBE_ARGB)
        assertTrue("分隔线 vs 瓣底 = ${pct(ratio)}，要求 ≥ 3", ratio >= MousePanelPalette.BOUNDARY_MIN_RATIO)
    }

    @Test
    fun separatorsMeetTheBoundaryCriterionOnTheChannel() {
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.SEPARATOR_ARGB, MousePanelPalette.CHANNEL_ARGB)
        assertTrue("分隔线 vs 中缝底 = ${pct(ratio)}，要求 ≥ 3", ratio >= MousePanelPalette.BOUNDARY_MIN_RATIO)
    }

    @Test
    fun translucentHalvesWouldBreakTheBoundaryCriterion() {
        // 这条是「两瓣为什么必须是实色」的证据：88% 的瓣压在白色远端上会被提亮，
        // 分隔线对它就掉到 3:1 以下。用户抱怨的「分不清边界」正是这么来的。
        val translucentLobe = 0xE02F353D.toInt()
        for (backdrop in MousePanelPalette.BACKDROPS) {
            val ratio = MousePanelPalette.contrastOn(MousePanelPalette.SEPARATOR_ARGB, translucentLobe, backdrop)
            if (backdrop == white) {
                assertTrue("半透明瓣压白底时分隔线 = ${pct(ratio)}，必然不足 3", ratio < MousePanelPalette.BOUNDARY_MIN_RATIO)
            }
        }
    }

    @Test
    fun translucentChannelWouldBreakTheBoundaryCriterionOnWhite() {
        // 中缝同理：88% 的中缝压在白底上让分隔线只剩 2.65:1，所以中缝也得是实色。
        val translucentChannel = 0xE023272E.toInt()
        val onWhite = MousePanelPalette.contrastOn(MousePanelPalette.SEPARATOR_ARGB, translucentChannel, white)
        val onBlack = MousePanelPalette.contrastOn(MousePanelPalette.SEPARATOR_ARGB, translucentChannel, black)
        assertTrue("半透明中缝压白底时分隔线 = ${pct(onWhite)}", onWhite < MousePanelPalette.BOUNDARY_MIN_RATIO)
        assertTrue("半透明中缝压黑底时分隔线 = ${pct(onBlack)}", onBlack >= MousePanelPalette.BOUNDARY_MIN_RATIO)
        val solid = MousePanelPalette.contrastRatio(MousePanelPalette.SEPARATOR_ARGB, MousePanelPalette.CHANNEL_ARGB)
        assertTrue("改成实色之后 = ${pct(solid)}，两种背景都是这个数", solid >= MousePanelPalette.BOUNDARY_MIN_RATIO)
    }

    @Test
    fun latchColourStandsOutFromTheNeutralFill() {
        val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LATCH_ARGB, MousePanelPalette.LOBE_ARGB)
        assertTrue("状态蓝 vs 中性瓣底 = ${pct(ratio)}，要求 ≥ 3", ratio >= MousePanelPalette.BOUNDARY_MIN_RATIO)
    }

    @Test
    fun latchEdgeStandsOutFromTheNeighbouringNeutral() {
        // 描边不是给状态蓝本身看的（亮蓝压在蓝上只有 1.78:1，那个方向本来就不该有对比），
        // 它是给「亮着的这半边」与相邻中性灰的分界看的：贴着它外面的必须是中性灰。
        for ((name, neutral) in listOf("瓣底" to MousePanelPalette.LOBE_ARGB, "中缝底" to MousePanelPalette.CHANNEL_ARGB)) {
            val ratio = MousePanelPalette.contrastRatio(MousePanelPalette.LATCH_EDGE_ARGB, neutral)
            assertTrue("锁存描边 vs $name = ${pct(ratio)}，要求 ≥ 3", ratio >= MousePanelPalette.BOUNDARY_MIN_RATIO)
        }
    }

    // ---------------- 口径本身 ----------------

    @Test
    fun bodyAlphaMatchesItsArgb() {
        assertEquals(
            "BODY_ALPHA 与 BODY_ARGB 的 alpha 必须是同一个数（改一处忘了另一处会让报告里的 88% 变成谎话）",
            (0.88 * 255).toInt(),
            MousePanelPalette.alphaOf(MousePanelPalette.BODY_ARGB),
        )
        assertEquals(0.88f, MousePanelPalette.BODY_ALPHA, 0.001f)
    }

    @Test
    fun bodyBaseColourIsTheRequestedOne() {
        assertEquals("机身底色 #23272E", 0x23, MousePanelPalette.redOf(MousePanelPalette.BODY_ARGB))
        assertEquals(0x27, MousePanelPalette.greenOf(MousePanelPalette.BODY_ARGB))
        assertEquals(0x2E, MousePanelPalette.blueOf(MousePanelPalette.BODY_ARGB))
        assertEquals("瓣底 #2F353D", 0x2F353D, MousePanelPalette.LOBE_ARGB and 0xFFFFFF)
        assertEquals("分隔线 #7A8290", 0x7A8290, MousePanelPalette.SEPARATOR_ARGB and 0xFFFFFF)
        assertEquals("标签 #F0F3F6", 0xF0F3F6, MousePanelPalette.LABEL_ARGB and 0xFFFFFF)
        assertEquals("状态蓝 #3D8BFD", 0x3D8BFD, MousePanelPalette.LATCH_ARGB and 0xFFFFFF)
        assertEquals("机身与中缝同色", MousePanelPalette.BODY_ARGB and 0xFFFFFF, MousePanelPalette.CHANNEL_ARGB and 0xFFFFFF)
    }

    @Test
    fun separatorIsOneAndAHalfDpWithTwoDpIconGaps() {
        assertEquals(1.5f, MousePanelPalette.SEPARATOR_DP, 0.001f)
        assertEquals(2, MousePanelPalette.ICON_GAP_DP)
    }

    @Test
    fun compositingIsExactAtTheEndpoints() {
        val opaque = 0xFF123456.toInt()
        assertEquals("不透明色压在任何背景上都是它自己", opaque, MousePanelPalette.compositedOver(opaque, white))
        val half = 0x80FF0000.toInt()
        val overWhite = MousePanelPalette.compositedOver(half, white)
        val overBlack = MousePanelPalette.compositedOver(half, black)
        assertTrue("半透明红压白底更亮", MousePanelPalette.relativeLuminance(overWhite) > MousePanelPalette.relativeLuminance(overBlack))
        assertEquals("纯黑与纯白的对比度是 21:1", 21.0, MousePanelPalette.contrastRatio(white, black), 0.01)
        assertEquals("同色对比度是 1:1", 1.0, MousePanelPalette.contrastRatio(white, white), 0.001)
    }
}
