package com.nycdesk.app.session

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 连接详情开关的语义（COL-80）：它只管自己，不许顺手改浮动窗口的显隐。
 *
 * 用户的原话是「诊断开关控制最顶上那块，点工具栏-面板出来的输入面板也要一个开关」——
 * 上一版的错不在于少一个按钮，而在于两块面板**共用一个可见性**。
 */
class PanelVisibilityTest {

    @Test
    fun defaultShowsBoth() {
        val v = PanelVisibility.DEFAULT
        assertTrue(v.diag)
        assertTrue(v.input)
    }

    @Test
    fun togglingDiagLeavesInputAlone() {
        val after = PanelVisibility.DEFAULT.toggledDiag()
        assertFalse(after.diag)
        // 这条就是「互不连动」：关掉连接详情不许把浮动窗口一起关掉。
        assertTrue(after.input)
    }

    @Test
    fun diagToggleRoundTrips() {
        // 点两次回到原样：开关不能有第三种状态（上一版「收起/展开」按两次就漂）。
        val v = PanelVisibility.DEFAULT
        assertTrue(v.toggledDiag().toggledDiag() == v)
    }
}
