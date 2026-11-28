package com.nycdesk.app.session

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 两块面板的开关语义（COL-80）：各自独立、互不连动、容器随「任一可见」显示。
 *
 * 用户的原话是「诊断开关控制最顶上那块，点工具栏-面板出来的输入面板也要一个开关」——
 * 换句话说，上一版的错不在于少一个按钮，而在于两块面板**共用一个可见性**：
 * 收起输入面板会连诊断条一起收，展开面板又必然把信息条拽出来。
 */
class PanelVisibilityTest {

    @Test
    fun defaultShowsBoth() {
        val v = PanelVisibility.DEFAULT
        assertTrue(v.diag)
        assertTrue(v.input)
        assertTrue(v.anyVisible)
    }

    @Test
    fun togglingInputLeavesDiagAlone() {
        val v = PanelVisibility.DEFAULT
        val after = v.toggledInput()
        assertFalse(after.input)
        // 这条就是「互不连动」：关输入面板不许顺手关掉诊断条。
        assertTrue(after.diag)
        assertTrue(after.anyVisible)
    }

    @Test
    fun togglingDiagLeavesInputAlone() {
        val after = PanelVisibility.DEFAULT.toggledDiag()
        assertFalse(after.diag)
        assertTrue(after.input)
        assertTrue(after.anyVisible)
    }

    @Test
    fun containerHidesOnlyWhenBothAreClosed() {
        var v = PanelVisibility.DEFAULT
        v = v.toggledDiag()
        assertTrue(v.anyVisible)  // 只剩输入面板：容器还得在
        v = v.toggledInput()
        assertFalse(v.anyVisible)  // 两块都收起：容器才消失
        v = v.toggledDiag()
        assertTrue(v.anyVisible)
    }

    @Test
    fun togglesRoundTrip() {
        // 点两次回到原样：开关不能有第三种状态（上一版「收起/展开」按两次就漂）。
        val v = PanelVisibility.DEFAULT
        assertTrue(v.toggledDiag().toggledDiag() == v)
        assertTrue(v.toggledInput().toggledInput() == v)
    }
}
