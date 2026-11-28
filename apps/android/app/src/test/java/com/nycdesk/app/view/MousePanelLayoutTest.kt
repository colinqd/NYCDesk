package com.nycdesk.app.view

import com.nycdesk.app.input.ButtonLatch
import com.nycdesk.app.input.MouseButtons
import com.nycdesk.app.input.TouchGestureTracker
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.PI

/**
 * 浮动鼠标面板的**几何**单测：形状、控件矩形、面积、点是否在轮廓内，全部是纯 Kotlin 事实。
 *
 * 为什么要量面积而不是「看起来小了」：用户的原话是「面板再小 50%」。
 * 改前那块是矩形，可以逐像素量（真机日志 `panel_rect=569x411`，density 2.75）。
 * 改后是鼠标轮廓，矩形外框里有四个空角 —— 所以这里同时钉住两个数：外框面积与轮廓面积，
 * 两个都不许超过改前的一半，报告里也两个都给。
 */
class MousePanelLayoutTest {

    // ---------- 尺寸 ----------

    /** 改前的整块矩形：真机 `panel_rect=569x411`（stage 2400x1080 / density 2.75），见 MousePanelLayout。 */
    private val oldAreaDp2 = MousePanelLayout.OLD_AREA_DP2

    @Test
    fun footprintIsAtMostHalfOfTheOldPanel() {
        val silhouette = MousePanelLayout.silhouetteAreaDp2()
        assertTrue(
            "轮廓面积 $silhouette dp² 必须 ≤ 改前矩形面积 $oldAreaDp2 dp² 的一半",
            silhouette <= oldAreaDp2 / 2f,
        )
    }

    @Test
    fun baselineIsTheOneMeasuredOnDevice() {
        // 基准值来自真机日志，不是估值：569×411 px / 2.75 = 206.9×149.5 dp。
        assertEquals(569f / 2.75f, MousePanelLayout.OLD_WIDTH_DP, 0.01f)
        assertEquals(411f / 2.75f, MousePanelLayout.OLD_HEIGHT_DP, 0.01f)
    }

    @Test
    fun boundingBoxAlsoShrinksBelowHalf() {
        val area = MousePanelLayout.boundingBoxAreaDp2()
        assertTrue("外框面积 $area dp² 也要 ≤ 改前的一半 $oldAreaDp2 dp²", area <= oldAreaDp2 / 2f)
    }

    @Test
    fun silhouetteIsSlimmerThanItsBoundingBox() {
        // 鼠标轮廓的四个外框角是空的：轮廓面积必须明显小于外框，否则「形状」只是画了条边。
        val silhouette = MousePanelLayout.silhouetteAreaDp2()
        val bounding = MousePanelLayout.boundingBoxAreaDp2()
        assertTrue("轮廓 $silhouette 应显著小于外框 $bounding", silhouette < bounding * 0.96f)
        assertTrue("也别小得离谱（> 0.75 外框）", silhouette > bounding * 0.75f)
    }

    @Test
    fun analyticAreaMatchesTheShapeItClaims() {
        // 解析面积与「逐点命中测试」的面积必须一致：两条路各写一份公式，对不上就说明
        // 画出来的轮廓与这里量的不是同一个形状。
        val analytic = MousePanelLayout.silhouetteAreaDp2()
        val sampled = sampleAreaDp2()
        assertEquals("解析面积 $analytic 与采样面积 $sampled 差太多", analytic, sampled, analytic * 0.01f)
    }

    private fun sampleAreaDp2(): Float {
        val step = 0.25f
        var inside = 0
        var total = 0
        var y = step / 2f
        while (y < MousePanelLayout.HEIGHT_DP) {
            var x = step / 2f
            while (x < MousePanelLayout.WIDTH_DP) {
                if (MousePanelLayout.contains(x, y)) inside++
                total++
                x += step
            }
            y += step
        }
        return inside.toFloat() / total.toFloat() * MousePanelLayout.WIDTH_DP * MousePanelLayout.HEIGHT_DP
    }

    // ---------- 轮廓形状 ----------

    @Test
    fun frontCornerIsRound() {
        // 前缘是圆弧：外框的四个角都不在轮廓里，而外框上沿的中点与正中点都在。
        assertFalse("左上角在弧外", MousePanelLayout.contains(1f, 1f))
        assertFalse("右上角在弧外", MousePanelLayout.contains(MousePanelLayout.WIDTH_DP - 1f, 1f))
        assertFalse("左下角在弧外", MousePanelLayout.contains(1f, MousePanelLayout.HEIGHT_DP - 1f))
        assertFalse("右下角在弧外", MousePanelLayout.contains(MousePanelLayout.WIDTH_DP - 1f, MousePanelLayout.HEIGHT_DP - 1f))
        assertTrue("上沿中点", MousePanelLayout.contains(MousePanelLayout.WIDTH_DP / 2f, 1f))
        assertTrue("正中", MousePanelLayout.contains(MousePanelLayout.WIDTH_DP / 2f, MousePanelLayout.HEIGHT_DP / 2f))
    }

    @Test
    fun rearIsNarrowerThanFront() {
        // 「上宽下窄」：后段两侧各收进 [MousePanelLayout.TAPER_DP]。
        val frontWidth = MousePanelLayout.widthAt(MousePanelLayout.FRONT_RADIUS_DP.toFloat())
        // 取收窄段结束那一行（再往下是后缘圆角，宽度还会继续收，那不是这条断言要说的事）。
        val rearWidth = MousePanelLayout.widthAt((MousePanelLayout.HEIGHT_DP - MousePanelLayout.REAR_RADIUS_DP - 1).toFloat())
        assertEquals("前段最宽处就是整宽", MousePanelLayout.WIDTH_DP.toFloat(), frontWidth, 0.01f)
        assertEquals(
            "收窄段的尽头 = 整宽 − 2×收窄量",
            (MousePanelLayout.WIDTH_DP - 2 * MousePanelLayout.TAPER_DP).toFloat(),
            rearWidth,
            1f,
        )
        val midWidth = MousePanelLayout.widthAt(
            (MousePanelLayout.TAPER_START_DP + MousePanelLayout.HEIGHT_DP - MousePanelLayout.REAR_RADIUS_DP) / 2f,
        )
        assertTrue("越往后越窄（中段 $midWidth）", midWidth < frontWidth && midWidth > rearWidth)
    }

    @Test
    fun seamSitsOnTheVerticalMidline() {
        // 中缝：滚轮槽与画在它两侧的分隔线都必须关于竖直中线对称，否则「左半 / 右半」会不对称。
        val slot = MousePanelLayout.slot()
        assertEquals(MousePanelLayout.WIDTH_DP.toFloat() / 2f, slot.centerXDp, 0.51f)
        assertEquals(
            "分隔线画在中缝上",
            MousePanelLayout.WIDTH_DP.toFloat() / 2f,
            MousePanelLayout.SEAM_X_DP.toFloat(),
            0.51f,
        )
    }

    // ---------- 控件布局 ----------

    @Test
    fun leftAndRightHalvesAreNarrowVerticalStrips() {
        val left = MousePanelLayout.leftHalf()
        val right = MousePanelLayout.rightHalf()
        assertTrue("左半是竖条（窄而高）", left.heightDp > left.widthDp * 2)
        assertTrue("右半是竖条（窄而高）", right.heightDp > right.widthDp * 2)
        assertEquals("左右两半等宽", left.widthDp, right.widthDp, 0.51f)
        assertEquals("左右两半同高同顶", left.topDp, right.topDp, 0.01f)
        assertTrue("左半在中线左边", left.rightDp <= MousePanelLayout.SEAM_X_DP)
        assertTrue("右半在中线右边", right.leftDp >= MousePanelLayout.SEAM_X_DP)
    }

    @Test
    fun wheelColumnStacksArrowMiddleArrow() {
        val up = MousePanelLayout.upArrow()
        val middle = MousePanelLayout.middleButton()
        val down = MousePanelLayout.downArrow()
        assertTrue("▲ 在中键上方", up.bottomDp <= middle.topDp)
        assertTrue("▼ 在中键下方", down.topDp >= middle.bottomDp)
        for (rect in listOf(up, middle, down)) {
            assertEquals("三颗都摆在中缝上", MousePanelLayout.SEAM_X_DP.toFloat(), rect.centerXDp, 0.51f)
            assertTrue("都在滚轮槽里", MousePanelLayout.slot().contains(rect))
        }
    }

    @Test
    fun iconGapsInTheWheelColumnAreThePaletteGap() {
        // 用户口径「滚轮槽在图标的上下之间留出可辨认的 2dp 间隔」：间隔由配色那一份常量推出，
        // 这里从几何反算回来，改任何一边都会有一处红。
        val up = MousePanelLayout.upArrow()
        val middle = MousePanelLayout.middleButton()
        val down = MousePanelLayout.downArrow()
        assertEquals(MousePanelPalette.ICON_GAP_DP.toFloat(), middle.topDp - up.bottomDp, 0.01f)
        assertEquals(MousePanelPalette.ICON_GAP_DP.toFloat(), down.topDp - middle.bottomDp, 0.01f)
        assertTrue("▼ 下沿要留在槽里", down.bottomDp < MousePanelLayout.slot().bottomDp)
    }

    @Test
    fun wheelColumnDoesNotOverlapTheHalves() {
        val slot = MousePanelLayout.slot()
        assertFalse("滚轮槽不许压左半", slot.overlaps(MousePanelLayout.leftHalf()))
        assertFalse("滚轮槽不许压右半", slot.overlaps(MousePanelLayout.rightHalf()))
        assertFalse(
            "三颗滚轮键不许压到按键条",
            listOf(MousePanelLayout.upArrow(), MousePanelLayout.middleButton(), MousePanelLayout.downArrow())
                .any { it.overlaps(MousePanelLayout.leftHalf()) || it.overlaps(MousePanelLayout.rightHalf()) },
        )
    }

    @Test
    fun middleAndArrowsAreBigEnoughToHit() {
        val middle = MousePanelLayout.middleButton()
        assertTrue("中键 ≈40dp（实得 ${middle.widthDp}x${middle.heightDp}）", middle.widthDp >= 36 && middle.heightDp >= 36)
        for ((name, rect) in listOf("▲" to MousePanelLayout.upArrow(), "▼" to MousePanelLayout.downArrow())) {
            assertTrue("$name 宽 ≥34dp", rect.widthDp >= 34)
            assertTrue("$name 高 ≥24dp", rect.heightDp >= 24)
        }
        val half = MousePanelLayout.leftHalf()
        assertTrue("左半宽 ≥32dp", half.widthDp >= 32)
        assertTrue("左半高 ≥96dp", half.heightDp >= 96)
    }

    @Test
    fun everyControlSitsInsideTheMouseOutline() {
        // 控件是矩形、轮廓是曲线：外框角会被裁掉是有意的（像真鼠标的键一样贴到机身边），
        // 但每颗控件的中心与大部分面积必须真的落在轮廓里，否则用户点的地方在「面板外」。
        for ((name, rect) in MousePanelLayout.controls()) {
            assertTrue("$name 的中心 (${rect.centerXDp}, ${rect.centerYDp}) 不在轮廓里", MousePanelLayout.contains(rect.centerXDp, rect.centerYDp))
            val inside = sampleInsideRatio(rect)
            assertTrue("$name 只有 ${(inside * 100).toInt()}% 的面积在轮廓里", inside >= 0.6f)
        }
    }

    // ---------- 关闭按钮（2026-11-28：22dp 圆点点不中，点空那一下穿透成远端右键） ----------

    @Test
    fun closeZoneIsAFullTouchTargetEvenThoughTheBodyCannotHoldIt() {
        val zone = MousePanelLayout.closeZone()
        assertEquals("可点区域宽 48dp", 48f, zone.widthDp, 0.01f)
        assertEquals("可点区域高 48dp", 48f, zone.heightDp, 0.01f)
        // 机体 112×136 里塞不下 48×48（栅格实测最好的窗口只有 1344/2304 dp²），
        // 所以热区允许伸出机体下沿一条带；那条带仍在**视图**里，因此照样属于面板的触摸范围，
        // 点偏了不会穿透到远端画面上去。
        assertTrue("热区不许伸出视图（否则就是穿透）", zone.bottomDp <= MousePanelLayout.VIEW_HEIGHT_DP + 0.01f)
        assertTrue("热区右沿不许伸出机体", zone.rightDp <= MousePanelLayout.WIDTH_DP.toFloat())
        assertTrue("热区在机体右下角", zone.leftDp >= MousePanelLayout.SEAM_X_DP)
        assertTrue("热区大部分在机体里", zone.topDp < MousePanelLayout.HEIGHT_DP)
    }

    @Test
    fun closeIconSitsInsideTheZoneAndTheOutline() {
        val icon = MousePanelLayout.closeIcon()
        val zone = MousePanelLayout.closeZone()
        assertTrue("图标 ≤20dp（好点靠热区，不靠把图标画大）", icon.widthDp <= 20f && icon.heightDp <= 20f)
        assertTrue("热区必须包住图标", zone.contains(icon))
        // 图标是圆的，只要它的外接框四个角都在轮廓里，整颗圆就绝不会被轮廓裁掉。
        for (x in listOf(icon.leftDp, icon.rightDp)) {
            for (y in listOf(icon.topDp, icon.bottomDp)) {
                assertTrue(
                    "图标角 ($x,$y) 落在轮廓外（会被裁成缺角）",
                    MousePanelLayout.contains(x - 0.01f, y - 0.01f),
                )
            }
        }
    }

    @Test
    fun closeZoneStealsNoOtherControlAndNoDragArea() {
        val zone = MousePanelLayout.closeZone()
        assertFalse("不许压 ▼", zone.overlaps(MousePanelLayout.downArrow()))
        assertFalse("不许压中键", zone.overlaps(MousePanelLayout.middleButton()))
        // 右瓣只允许被压到底部 4dp：那一段本来就被轮廓收窄裁掉大半，剩下的仍是整条竖条。
        val right = MousePanelLayout.rightHalf()
        assertTrue("压到右瓣 ${right.bottomDp - zone.topDp}dp（上限 4dp）", right.bottomDp - zone.topDp <= 4.01f)
        // 拖动区与关闭热区**不重叠**：拖面板与关面板不能抢同一下手势。
        assertFalse("拖动区与关闭热区重叠", MousePanelLayout.gripZone().overlaps(zone))
        val grip = MousePanelLayout.gripZone()
        assertTrue("拖动区仍有 ${grip.widthDp}x${grip.heightDp}dp，太小就拖不动",
            grip.widthDp >= 48f && grip.heightDp >= 20f)
    }

    @Test
    fun palmAreaStaysFreeForDragging() {
        // 手掌区（按键条以下）不许被任何**画出来的**控件占住：面板「按空白处拖动」靠的就是它。
        val palmTop = MousePanelLayout.leftHalf().bottomDp
        val palm = MousePanelLayout.Box(0f, palmTop, MousePanelLayout.WIDTH_DP.toFloat(), MousePanelLayout.HEIGHT_DP.toFloat())
        for ((name, rect) in MousePanelLayout.controls()) {
            assertFalse("$name 占住了手掌区", palm.overlaps(rect))
        }
        // 关闭热区确实伸进手掌区右半边（机体里塞不下 48×48），但左半边整块留白，
        // 且与热区零重叠 —— 「拖面板」与「关面板」不会抢同一下手势。
        val grip = MousePanelLayout.gripZone()
        assertTrue("手掌区左半要能落手", MousePanelLayout.contains(grip.centerXDp, grip.centerYDp))
        assertTrue("手掌区左半要能拖", grip.widthDp >= 48f)
    }

    private fun sampleInsideRatio(rect: MousePanelLayout.Box): Float {
        var inside = 0
        var total = 0
        for (j in 0..4) {
            for (i in 0..4) {
                val x = rect.leftDp + (i + 0.5f) / 5f * rect.widthDp
                val y = rect.topDp + (j + 0.5f) / 5f * rect.heightDp
                if (MousePanelLayout.contains(x, y)) inside++
                total++
            }
        }
        return inside.toFloat() / total.toFloat()
    }

    // ---------- 锁存高亮（与既有 ButtonLatch 同一份状态） ----------

    @Test
    fun panelHasExactlyTheThreeMouseButtons() {
        assertEquals(
            listOf(TouchGestureTracker.BUTTON_LEFT, TouchGestureTracker.BUTTON_MIDDLE, TouchGestureTracker.BUTTON_RIGHT),
            MousePanelLayout.BUTTONS,
        )
    }

    @Test
    fun exactlyOneHalfLightsAtATime() {
        // 面板上的高亮只读 ButtonLatch.held，没有第二份布尔；互斥因此天然成立。
        val latch = ButtonLatch()
        for (button in MousePanelLayout.BUTTONS) {
            latch.toggle(button)
            val lit = MousePanelLayout.BUTTONS.filter { MouseButtons.panelVisual(it, latch.held).latched }
            assertEquals("锁上 $button 时亮的必须只有它", listOf(button), lit)
        }
        latch.release()
        assertEquals("全释放后一颗都不亮", emptyList<String>(), MousePanelLayout.BUTTONS.filter {
            MouseButtons.panelVisual(it, latch.held).latched
        })
    }

    @Test
    fun halfHighlightCoversTheWholeLobe() {
        // 「锁存时整块高亮对应半边」：高亮矩形要盖住该半边的可见区域（宽=半宽、高=按键条高）。
        val left = MousePanelLayout.leftHalf()
        assertEquals((MousePanelLayout.WIDTH_DP - MousePanelLayout.SLOT_WIDTH_DP) / 2f, left.widthDp, 0.01f)
        assertTrue("高亮条够高（${left.heightDp}dp）", left.heightDp >= 90f)
    }

    @Test
    fun cornerRadiusKeepsTheOutlineReproducible() {
        // 圆弧半径不能大于它所在的边，否则路径会自己打结（画出来是一个缺角）。
        assertTrue(MousePanelLayout.FRONT_RADIUS_DP * 2 <= MousePanelLayout.WIDTH_DP)
        assertTrue(MousePanelLayout.REAR_RADIUS_DP <= MousePanelLayout.HEIGHT_DP - MousePanelLayout.TAPER_START_DP)
        assertTrue(MousePanelLayout.FRONT_RADIUS_DP < MousePanelLayout.TAPER_START_DP)
        assertTrue("后缘半径 < 前缘半径：前端更圆", MousePanelLayout.REAR_RADIUS_DP < MousePanelLayout.FRONT_RADIUS_DP)
    }

    @Test
    fun areaFormulaIsTheOneDocumentedInTheCode() {
        // 面积由四段拼出来：前缘圆角带 + 直边带 + 收窄带 + 后缘圆角带。
        val front = MousePanelLayout.FRONT_RADIUS_DP.toFloat()
        val rear = MousePanelLayout.REAR_RADIUS_DP.toFloat()
        val w = MousePanelLayout.WIDTH_DP.toFloat()
        val taper = MousePanelLayout.TAPER_DP.toFloat()
        val corner = { r: Float -> r * r * (1f - PI.toFloat() / 4f) }
        val expected = w * front - 2f * corner(front) +
            w * (MousePanelLayout.TAPER_START_DP - front) +
            (w - taper) * (MousePanelLayout.HEIGHT_DP - rear - MousePanelLayout.TAPER_START_DP) +
            (w - 2f * taper) * rear - 2f * corner(rear)
        assertEquals(expected, MousePanelLayout.silhouetteAreaDp2(), 1f)
    }
}
