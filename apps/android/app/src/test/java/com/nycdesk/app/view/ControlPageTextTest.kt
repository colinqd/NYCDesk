package com.nycdesk.app.view

import com.nycdesk.app.session.ControlLane
import com.nycdesk.app.session.LanePhase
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
    fun `文件那一行是按钮：动词标签与动作读屏文案，不是开关的状态词`() {
        // 用户 2026-12-18：文件开关改按钮（与桌面口径一致），入口行为不变（点了进文件管理）。
        assertEquals("打开", ControlPageText.FILE_ACTION_LABEL)
        assertEquals("文件：打开文件管理", ControlPageText.fileActionDescription())
        // 短标签仍是「文件」：行标题不该因为控件形态变了就改名。
        assertEquals("文件", ControlPageText.shortLabel(ControlLane.FILE))
        // 按钮上是动词而不是状态词：四个通道的开关才说「开/关」。
        assertNotEquals("开", ControlPageText.FILE_ACTION_LABEL)
        assertNotEquals("关", ControlPageText.FILE_ACTION_LABEL)
    }
}
