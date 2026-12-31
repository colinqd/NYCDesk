package com.nycdesk.app.view

import com.nycdesk.app.session.state.ControlLane
import com.nycdesk.app.session.state.LanePhase
import org.junit.Assert.*
import org.junit.Test

/**
 * 控制页按钮上的字（用户 2026-12-12：「按钮和布局太难看，减少无用的文字」）。
 *
 * 这些判据只能靠数像素之外的方式钉住：改前每枚按钮常显一行 11sp 灰字说明，五枚叠起来
 * 半屏都是字，而单测、编译、CI 全是绿的 —— 「文字太多」不会让任何一道门禁变红。
 */
class ControlPageTextTest {

    @Test
    fun `状态词只有三种`() {
        assertEquals("开", ControlPageText.caption(LanePhase.ON))
        assertEquals("关", ControlPageText.caption(LanePhase.OFF))
        assertEquals("不可用", ControlPageText.caption(LanePhase.UNAVAILABLE))
    }

    @Test
    fun `原因只在不可用时出现`() {
        assertTrue(ControlPageText.hintVisible(LanePhase.UNAVAILABLE))
        assertFalse("开态不该再占一行说明", ControlPageText.hintVisible(LanePhase.ON))
        assertFalse("关态不该再占一行说明", ControlPageText.hintVisible(LanePhase.OFF))
    }

    @Test
    fun `按钮上的名字都不超过四个字`() {
        // 两列网格在 360dp 竖屏下每枚约 160dp 宽：五个字就会折行，折行之后整行高度由它决定，
        // 那一行的按钮就比别的行高 —— 看着就是没对齐。
        for (lane in ControlLane.values()) {
            val label = ControlPageText.shortLabel(lane)
            assertTrue("「$label」太长，半屏按钮放不下", label.length <= 4)
            assertTrue("「$label」不能为空", label.isNotEmpty())
        }
    }

    @Test
    fun `文件互传在按钮上叫文件`() {
        // 抽屉里仍是「文件互传」（整行不缺宽度）；按钮那里只留最短的够认的词。
        assertEquals("文件互传", ControlLane.FILE.label)
        assertEquals("文件", ControlPageText.shortLabel(ControlLane.FILE))
    }

    @Test
    fun `五条通道的名字互不相同`() {
        val names = ControlLane.values().map { ControlPageText.shortLabel(it) }
        assertEquals("名字重复会让两枚按钮看起来是同一个", names.size, names.toSet().size)
    }

    @Test
    fun `文件那一行没有按钮：整行点击进文件管理页，读屏文案说清去哪`() {
        // 用户 2026-12-15/12-18：文件不是一个开关；2026-12-31（NYCD-494）收敛成整行点击进文件管理页。
        assertEquals("文件", ControlPageText.shortLabel(ControlLane.FILE))
        assertEquals("文件：打开文件管理", ControlPageText.fileActionDescription())
        val source = com.nycdesk.app.support.MainActivitySource.textOf("view/ControlPageText.kt")
        assertFalse("「打开」按钮的标签已删除", source.contains("FILE_ACTION_LABEL"))
        assertFalse("「面板」按钮的标签已删除", source.contains("FILE_PANEL_LABEL"))
        assertFalse("浮层的读屏文案已删除", source.contains("filePanelDescription"))
    }

    /**
     * 文件那一行只有一个入口：整行点击进全屏文件管理页（NYCD-494）。
     *
     * 改前有三个入口、两个目的地（整行点击与【打开】进文件管理页，【面板】进画面页浮层）；
     * 这里钉住「按钮没了、整行点击还在」，并且不再出现第二个动作的词。
     */
    @Test
    fun `文件那一行只有整行点击一个入口`() {
        val source = com.nycdesk.app.support.MainActivitySource.textOf("view/ControlPageText.kt")
        assertFalse("不许再出现第二个动作（面板）", source.contains("面板"))
        val session = com.nycdesk.app.support.MainActivitySource.textOf("MainActivitySession.kt")
        val row = com.nycdesk.app.support.MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.buildControlLaneRow(",
            "row.setOnClickListener",
        )
        assertFalse("文件行右侧不再放任何按钮", row.contains("ui.action("))
        assertTrue("整行点击仍然进 onControlLaneTapped(FILE)", session.contains("row.setOnClickListener { onControlLaneTapped(lane) }"))
    }
}
