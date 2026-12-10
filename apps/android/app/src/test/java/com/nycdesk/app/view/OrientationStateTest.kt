package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 方向偏好的状态机单测。
 *
 * 这些规则全部会被用户**按**出来（自动旋转在用户机器上是关的，App 内按钮是他唯一能转屏的路），
 * 而真机上验一条要装包 + 转屏 + 看画面，所以把「循环顺序」「锁定取哪一极」「解锁回到哪条规则」
 * 钉在这里，真机只验「按下去真的转了、界面跟着重排」。
 */
class OrientationStateTest {

    @Test
    fun rotate_cyclesAutoLandscapePortrait() {
        var state = OrientationState()
        assertEquals(OrientationChoice.AUTO, state.choice)
        state = state.rotate()
        assertEquals(OrientationChoice.LANDSCAPE, state.choice)
        state = state.rotate()
        assertEquals(OrientationChoice.PORTRAIT, state.choice)
        state = state.rotate()
        assertEquals("转一圈要回到自动，否则用户永远回不到系统策略", OrientationChoice.AUTO, state.choice)
    }

    @Test
    fun requested_autoFollowsSystem() {
        // 自动 = 把方向交回系统；用户机器 LAB 关着时它保持当前方向（这是系统的选择，不是 App 的）。
        assertEquals(
            RequestedOrientation.UNSPECIFIED,
            OrientationState().requested(ScreenDirection.PORTRAIT),
        )
    }

    @Test
    fun requested_forcedModesIgnoreCurrentDirection() {
        val landscape = OrientationState(choice = OrientationChoice.LANDSCAPE)
        val portrait = OrientationState(choice = OrientationChoice.PORTRAIT)
        // 强制横屏：不管此刻是竖是横都请求横屏（否则「转过去」在竖屏下会变成空操作）。
        assertEquals(RequestedOrientation.LANDSCAPE, landscape.requested(ScreenDirection.PORTRAIT))
        assertEquals(RequestedOrientation.LANDSCAPE, landscape.requested(ScreenDirection.LANDSCAPE))
        assertEquals(RequestedOrientation.PORTRAIT, portrait.requested(ScreenDirection.LANDSCAPE))
    }

    @Test
    fun lock_pinsCurrentDirectionNotTheChoice() {
        // 自动 + 锁定 = 钉住此刻这一极：系统 LAB 开着也不会被传感器转走。
        val lockedPortrait = OrientationState(choice = OrientationChoice.AUTO, locked = true)
        assertEquals(RequestedOrientation.PORTRAIT, lockedPortrait.requested(ScreenDirection.PORTRAIT))
        val lockedLandscape = lockedPortrait.copy(locked = true)
        assertEquals(RequestedOrientation.LANDSCAPE, lockedLandscape.requested(ScreenDirection.LANDSCAPE))
    }

    @Test
    fun lock_togglesBackToChoiceRule() {
        val before = OrientationState(choice = OrientationChoice.LANDSCAPE)
        val locked = before.toggleLock()
        assertTrue(locked.locked)
        // 解绑之后回到「强制横屏」这条规则，而不是掉回自动 —— 用户锁之前就是强制横屏。
        assertFalse(before.locked)
        assertEquals(RequestedOrientation.LANDSCAPE, before.requested(ScreenDirection.PORTRAIT))
    }

    @Test
    fun rotate_releasesLock() {
        val locked = OrientationState(choice = OrientationChoice.PORTRAIT, locked = true)
        val rotated = locked.rotate()
        assertFalse("按旋转就是要转过去，不该被上一轮的锁定继续钉住", rotated.locked)
        assertEquals(OrientationChoice.AUTO, rotated.choice)
    }

    @Test
    fun labels_showTheRuleAndWhichWayItIsLocked() {
        assertEquals("旋转·自动", OrientationState().rotateLabel)
        assertEquals("旋转·横屏", OrientationState(choice = OrientationChoice.LANDSCAPE).rotateLabel)
        assertEquals("锁定", OrientationState().lockLabel(ScreenDirection.PORTRAIT))
        // 锁着的时候必须写清锁到哪一极：只写「已锁定」的话转屏之后就说不清锁的是横还是竖。
        val locked = OrientationState(locked = true)
        assertEquals("锁定·横", locked.lockLabel(ScreenDirection.LANDSCAPE))
        assertEquals("锁定·竖", locked.lockLabel(ScreenDirection.PORTRAIT))
    }

    @Test
    fun launch_requestsPortraitWhenTheAppComesUpLandscape() {
        // 上次退出时方向停在横屏、Activity 也起在横屏：冷启动必须自己扳回竖屏（COL-247）。
        assertEquals(
            RequestedOrientation.PORTRAIT,
            OrientationState.launchRequest(ScreenDirection.LANDSCAPE),
        )
    }

    @Test
    fun launch_leavesRotationToTheSystemWhenAlreadyPortrait() {
        // 已经竖屏就什么都别请求：请求 PORTRAIT 等于把竖屏钉死，会话中把手机横过来就转不动了。
        assertEquals(
            RequestedOrientation.UNSPECIFIED,
            OrientationState.launchRequest(ScreenDirection.PORTRAIT),
        )
    }
}
