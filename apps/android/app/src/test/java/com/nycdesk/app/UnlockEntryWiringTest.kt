package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.*
import org.junit.Test

/**
 * NYCD-474 复审 F2/F3 的接线判据（Android 远程解锁入口）。
 *
 * 为什么读源码：JVM 单测不能建真 `MainActivity`（`onCreate` 会起 socket/前台服务，
 * `HostEngine.get()` 单例还会毒 18 条无关 TLS 用例，见 `ModeSwitchWiringTest`）。
 * 状态机层的「未就绪不发包、不扣次数」由 `RemoteUnlockStateTest` 行为钉住；这里钉住
 * Activity 三条入口（底栏、抽屉、onUnlockTapped）真的共用 `gate() == READY`，以及会话
 * 结束真的无条件清在途口令。路径找不到直接失败，不 skip（同 `ControllerPageTest` 口径）。
 */
class UnlockEntryWiringTest {

    private val dock: String = MainActivitySource.textOf("MainActivityDock.kt")
    private val session: String = MainActivitySource.textOf("MainActivitySession.kt")
    private val mainActivity: String = MainActivitySource.textOf("MainActivity.kt")

    private fun sessionSection(start: String, end: String): String =
        MainActivitySource.sectionIn(session, start, end)

    @Test
    fun drawerUnlockRowGoesThroughTheGateWrapper() {
        val rows = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.onDrawerRowTapped(",
            "internal fun MainActivity.setDockRowValue(",
        )
        assertTrue(
            "抽屉「远程解锁」行必须走底栏同一个 gate 包装 onUnlockSlotTapped()",
            rows.contains("SessionDock.ROW_UNLOCK -> onUnlockSlotTapped()"),
        )
        assertFalse(
            "不许直接调 onUnlockTapped() 绕过 gate()",
            rows.contains("SessionDock.ROW_UNLOCK -> onUnlockTapped()"),
        )
    }

    @Test
    fun dockSlotAndDrawerShareTheSameGateDecision() {
        val slot = sessionSection(
            "internal fun MainActivity.onUnlockSlotTapped(",
            "internal fun MainActivity.onUnlockTapped(",
        )
        assertTrue("只有 READY 才进解锁入口", slot.contains("UnlockGate.READY -> onUnlockTapped()"))
        assertTrue("非 READY 要给能照做的原因", slot.contains("showSessionNotice(remoteUnlock.gateReason())"))
        assertFalse("非 READY 分支不许进解锁入口", slot.contains("else -> onUnlockTapped"))
    }

    @Test
    fun unlockTappedFailsClosedOnGateBeforePromptingOrSending() {
        val unlock = sessionSection(
            "internal fun MainActivity.onUnlockTapped(",
            "internal fun MainActivity.sendUnlockAttempt(",
        )
        val gateGuard = unlock.indexOf("remoteUnlock.gate() != UnlockGate.READY")
        assertTrue("onUnlockTapped 自己必须先要求 gate() == READY（抽屉/未来入口也绕不过）", gateGuard >= 0)
        val notice = unlock.indexOf("showSessionNotice(remoteUnlock.gateReason())")
        assertTrue("gate 不通过必须给出原因并返回", notice > gateGuard)
        val recall = unlock.indexOf("unlockSecrets.recall()")
        val prompt = unlock.indexOf("AlertDialog.Builder(this)")
        val send = unlock.indexOf("sendUnlockAttempt(")
        assertTrue("记住的密码自动发送必须在 gate 之后", recall > gateGuard && send > gateGuard)
        assertTrue("口令输入框必须在 gate 之后", prompt > gateGuard)
        assertFalse("入口判据只认 gate()，不许再按 canAttempt 各自为政", unlock.contains("remoteUnlock.canAttempt"))
        assertFalse("服务已停止也由 gate() 统一拦截", unlock.contains("remoteUnlock.serviceRunning == false"))
    }

    @Test
    fun drawerUnlockRowIsEnabledOnlyWhenGateIsReady() {
        val ui = sessionSection(
            "internal fun MainActivity.applyUnlockUi()",
            "internal fun MainActivity.onLockShareState(",
        )
        assertTrue(
            "抽屉「远程解锁」行必须按 gate()==READY 启用（canAttempt 不看服务状态）",
            ui.contains("setDockRowEnabled(SessionDock.ROW_UNLOCK, gate == UnlockGate.READY)"),
        )
        assertFalse(ui.contains("setDockRowEnabled(SessionDock.ROW_UNLOCK, remoteUnlock.canAttempt)"))
        val gateDecl = ui.indexOf("val gate = remoteUnlock.gate()")
        val enable = ui.indexOf("setDockRowEnabled(SessionDock.ROW_UNLOCK, gate == UnlockGate.READY)")
        assertTrue("gate 必须在启用行之前算好", gateDecl in 0 until enable)
    }

    @Test
    fun sessionEndClearsPendingUnlockPasswordUnconditionally() {
        val close = sessionSection(
            "internal fun MainActivity.closeSessionResources()",
            "internal fun MainActivity.sessionDropped(",
        )
        val clearAt = close.indexOf("pendingUnlockPassword.clear()")
        val endedAt = close.indexOf("remoteUnlock.onSessionEnded()")
        assertTrue("会话结束必须清掉在途解锁口令（NYCD-474 F3）", clearAt >= 0)
        assertTrue("清理必须与 remoteUnlock.onSessionEnded() 在同一条路径上", endedAt >= 0 && clearAt > endedAt)
        val clearLine = close.lines().first { it.contains("pendingUnlockPassword.clear()") }.trim()
        assertEquals("清零必须是无条件的（不能挂在 ack/超时/if 分支里）", "pendingUnlockPassword.clear()", clearLine)
    }

    @Test
    fun pendingUnlockPasswordIsWipeableAndEveryConclusionClearsIt() {
        assertTrue(
            "在途口令必须是可擦持有者（不能是不可变 String 字段）",
            mainActivity.contains("internal val pendingUnlockPassword = PendingSecret()"),
        )
        assertFalse(mainActivity.contains("internal var pendingUnlockPassword: String?"))
        val send = sessionSection(
            "internal fun MainActivity.sendUnlockAttempt(",
            "internal fun MainActivity.scheduleUnlockTimeout(",
        )
        assertTrue("发送前把口令交给可擦持有者", send.contains("pendingUnlockPassword.hold(password)"))
        assertTrue("发送异常要清零", send.contains("pendingUnlockPassword.clear()"))
        val timeout = sessionSection(
            "internal fun MainActivity.scheduleUnlockTimeout(",
            "internal fun MainActivity.onUnlockServiceTapped(",
        )
        assertTrue("超时要清零", timeout.contains("pendingUnlockPassword.clear()"))
        val ack = sessionSection(
            "internal fun MainActivity.onUnlockAck(",
            "internal fun MainActivity.applyRemoteControlUi(",
        )
        assertTrue("取口令副本用于成功写回 Keystore", ack.contains("pendingUnlockPassword.reveal()"))
        assertTrue("收到 ack 要清零", ack.contains("pendingUnlockPassword.clear()"))
    }
}
