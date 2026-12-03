package com.nycdesk.app.view

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 常驻入口条默认位置的单测。
 *
 * 覆盖意义（NYCD-126）：用户要的是「不先展开任何折叠容器就能敲字」。真机上能验证的只有
 * 「点一下之后输入法弹没弹」，而「这枚入口一进会话会不会被别的东西压住」「输入法弹起来
 * 之后它还看不看得见」是纯几何 —— 这两条弄错了，功能在代码里全对、用户还是点不到，
 * 而排查起来只能靠手指在真机上一点点试。所以把默认锚点与其余四块浮动件的默认锚点
 * 放进同一个坐标系里算一遍。
 *
 * 其余四块的默认值镜像自 MainActivity（改那边就要改这张表）：
 *   * 工具条 [ToolbarAnchor.DEFAULT] = (1.0, 1.0)，名义 250×40dp；
 *   * 信息面板 INFO_DEFAULT_X/Y = 0.24 / 0.30，宽 260dp，高约 120dp；
 *   * 控制面板 CONTROL_DEFAULT_X/Y = 0.78 / 0.30，宽 300dp，展开后约 340dp；
 *   * 鼠标面板 PANEL_ANCHOR_DEFAULT = (1.0, 0.62)，112×148dp（[MousePanelLayout]）。
 *
 * 坐标一律用 dp 当像素（density = 1）：判据与密度无关，数字也念得出来。
 */
class KeyboardDockLayoutTest {

    private val margin = 6 // MainActivity.TOOLBAR_MARGIN_DP

    private data class Box(val left: Int, val top: Int, val right: Int, val bottom: Int) {
        fun overlaps(other: Box): Boolean =
            left < other.right && other.left < right && top < other.bottom && other.top < bottom
    }

    private fun place(
        anchor: ToolbarAnchor,
        width: Int,
        height: Int,
        stageWidth: Int,
        stageHeight: Int,
    ): Box {
        val pos = FloatingToolbar.place(anchor, width, height, stageWidth, stageHeight, margin)
        return Box(pos.left, pos.top, pos.left + width, pos.top + height)
    }

    /** 竖屏手机（1080×2400 @2.75x → 393×873dp）与横屏（873×393dp）：远程桌面最常用的两个姿态。 */
    private val portrait = 393 to 873
    private val landscape = 873 to 393

    private fun toolbar(stageWidth: Int, stageHeight: Int) =
        place(ToolbarAnchor.DEFAULT, 250, 40, stageWidth, stageHeight)

    private fun mousePanel(stageWidth: Int, stageHeight: Int) =
        place(ToolbarAnchor(1.0, 0.62, collapsed = true), MousePanelLayout.WIDTH_DP, MousePanelLayout.VIEW_HEIGHT_DP, stageWidth, stageHeight)

    private fun infoPanel(stageWidth: Int, stageHeight: Int) =
        place(ToolbarAnchor(0.24, 0.30), 260, 120, stageWidth, stageHeight)

    private fun controlPanel(stageWidth: Int, stageHeight: Int) =
        place(ToolbarAnchor(0.78, 0.30), 300, 340, stageWidth, stageHeight)

    /** 收起态：就只有那一行入口。 */
    private fun dockRow(stageWidth: Int, stageHeight: Int) = place(
        ToolbarAnchor(KeyboardDockLayout.DEFAULT_X, KeyboardDockLayout.DEFAULT_Y),
        KeyboardDockLayout.ROW_WIDTH_DP, KeyboardDockLayout.ROW_HEIGHT_DP, stageWidth, stageHeight,
    )

    /** 展开态：入口行 + 输入区。 */
    private fun dockOpen(stageWidth: Int, stageHeight: Int) = place(
        ToolbarAnchor(KeyboardDockLayout.DEFAULT_X, KeyboardDockLayout.DEFAULT_Y),
        KeyboardDockLayout.WIDTH_DP,
        KeyboardDockLayout.BODY_HEIGHT_DP + KeyboardDockLayout.ROW_HEIGHT_DP,
        stageWidth, stageHeight,
    )

    @Test
    fun `入口收起时默认不压住其余四块浮动件（竖屏）`() {
        val (w, h) = portrait
        val dock = dockRow(w, h)
        assertFalse("与工具条重叠：$dock vs ${toolbar(w, h)}", dock.overlaps(toolbar(w, h)))
        assertFalse("与鼠标面板重叠：$dock vs ${mousePanel(w, h)}", dock.overlaps(mousePanel(w, h)))
        assertFalse("与信息面板重叠：$dock vs ${infoPanel(w, h)}", dock.overlaps(infoPanel(w, h)))
        assertFalse("与控制面板重叠：$dock vs ${controlPanel(w, h)}", dock.overlaps(controlPanel(w, h)))
    }

    @Test
    fun `入口收起时默认不压住其余四块浮动件（横屏）`() {
        val (w, h) = landscape
        val dock = dockRow(w, h)
        assertFalse("与工具条重叠：$dock vs ${toolbar(w, h)}", dock.overlaps(toolbar(w, h)))
        assertFalse("与鼠标面板重叠：$dock vs ${mousePanel(w, h)}", dock.overlaps(mousePanel(w, h)))
        assertFalse("与信息面板重叠：$dock vs ${infoPanel(w, h)}", dock.overlaps(infoPanel(w, h)))
        assertFalse("与控制面板重叠：$dock vs ${controlPanel(w, h)}", dock.overlaps(controlPanel(w, h)))
    }

    @Test
    fun `入口展开后仍然整块落在输入法够不到的上半屏（竖屏）`() {
        val (w, h) = portrait
        val dock = dockOpen(w, h)
        assertTrue("展开后的输入区下沿 ${dock.bottom} 越过了 ${(h * (1.0 - IME_MAX_FRACTION)).toInt()}",
            dock.bottom <= h * (1.0 - IME_MAX_FRACTION) + 1)
    }

    @Test
    fun `入口展开后仍然整块落在输入法够不到的上半屏（横屏）`() {
        val (w, h) = landscape
        val dock = dockOpen(w, h)
        assertTrue("展开后的输入区下沿 ${dock.bottom} 越过了 ${(h * (1.0 - IME_MAX_FRACTION)).toInt()}",
            dock.bottom <= h * (1.0 - IME_MAX_FRACTION) + 1)
    }

    @Test
    fun `入口展开后不压住工具条与鼠标面板（两个方向）`() {
        for ((name, size) in listOf("竖屏" to portrait, "横屏" to landscape)) {
            val (w, h) = size
            val dock = dockOpen(w, h)
            assertFalse("$name 与工具条重叠：$dock vs ${toolbar(w, h)}", dock.overlaps(toolbar(w, h)))
            assertFalse("$name 与鼠标面板重叠：$dock vs ${mousePanel(w, h)}", dock.overlaps(mousePanel(w, h)))
            assertFalse("$name 与控制面板重叠：$dock vs ${controlPanel(w, h)}", dock.overlaps(controlPanel(w, h)))
        }
    }

    @Test
    fun `转屏后入口整块回到屏内`() {
        // 用户把入口拖到过各种位置（含右下角与控制面板的默认位置），转屏后必须还点得到。
        val dragged = listOf(
            ToolbarAnchor(0.0, 0.0), ToolbarAnchor(1.0, 1.0),
            ToolbarAnchor(0.78, 0.30), ToolbarAnchor(1.0, 0.62),
        )
        for ((name, size) in listOf("竖屏" to portrait, "横屏" to landscape)) {
            val (w, h) = size
            for (anchor in dragged) {
                val box = place(anchor, KeyboardDockLayout.ROW_WIDTH_DP, KeyboardDockLayout.ROW_HEIGHT_DP, w, h)
                assertTrue("$name $anchor 跑到左边外：$box", box.left >= margin)
                assertTrue("$name $anchor 跑到上边外：$box", box.top >= margin)
                assertTrue("$name $anchor 跑到右边外：$box", box.right <= w - margin)
                assertTrue("$name $anchor 跑到下边外：$box", box.bottom <= h - margin)
            }
        }
    }

    private companion object {
        /**
         * 输入法最多占屏幕多高。真机的输入法是 35%~45%，取上限做判据：入口与输入区
         * 必须落在这条线以上，否则用户点开就被自己的键盘盖住。
         */
        const val IME_MAX_FRACTION = 0.45
    }
}
