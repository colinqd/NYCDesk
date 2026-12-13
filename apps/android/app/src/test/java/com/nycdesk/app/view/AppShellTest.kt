package com.nycdesk.app.view

import com.nycdesk.app.view.ConnectScreen.Phase
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 页面骨架的口径：导航顺序、状态条那一行、徽标语气（规格 §2）。
 *
 * 这些断言都是**会被人手改坏**的地方：导航顺序是用户的位置记忆，状态条是三端共用的
 * 一句话，语气决定「连上了」是绿还是红。改坏了界面仍然能跑，只有断言会响。
 */
class AppShellTest {

    @Test
    fun navIsRoleControlledControllerSettings() {
        assertEquals(
            listOf(
                AppShell.Page.ROLE,
                AppShell.Page.CONTROLLED,
                AppShell.Page.CONTROLLER,
                AppShell.Page.SETTINGS,
            ),
            AppShell.NAV,
        )
        assertEquals(listOf("主页", "被控端", "主控端", "设置"), AppShell.NAV.map { it.navLabel })
    }

    @Test
    fun eachPageHasItsOwnTitleAndDescription() {
        assertEquals(4, AppShell.NAV.map { it.title }.toSet().size)
        for (page in AppShell.NAV) {
            assertTrue(page.title.isNotBlank())
            assertTrue(AppShell.navDescription(page).startsWith(page.title))
        }
    }

    /**
     * 状态条三段：`连接 <词> · 被控 <词> · 版本`。
     *
     * 两段都带前缀是刻意的：光看「已连接」分不清说的是主控这条会话还是本机被控那件事。
     * 三个词各自只有一个来源（[Phase] 与被控状态机），页面不再自己印。
     */
    @Test
    fun statusBarNamesBothFactsInOrder() {
        assertEquals("连接 已连接", AppShell.connectLabel(Phase.CONNECTED))
        assertEquals("连接 未连接", AppShell.connectLabel(Phase.IDLE))
        assertEquals("被控 等待连接", AppShell.controlledLabel("等待连接"))
        assertEquals("被控 未开启", AppShell.controlledLabel("未开启"))
    }

    @Test
    fun toneMapsPhaseToTheSameFourWords() {
        assertEquals(AppShell.Tone.NEUTRAL, AppShell.toneFor(Phase.IDLE))
        assertEquals(AppShell.Tone.PRIMARY, AppShell.toneFor(Phase.CONNECTING))
        assertEquals(AppShell.Tone.SUCCESS, AppShell.toneFor(Phase.CONNECTED))
        assertEquals(AppShell.Tone.DANGER, AppShell.toneFor(Phase.FAILED))
        for (phase in Phase.entries) {
            assertTrue(phase.label.isNotBlank())
        }
    }

    @Test
    fun shellStepsAsideForTheSession() {
        // 会话期间顶栏/导航/状态条必须全部让位：它们占的高度正是画面最缺的。
        assertFalse(AppShell.shellVisibleInSession())
    }
}
