package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 隐私屏交互诊断的接线断言（JVM 单测建不出真 MainActivity，只能读源码形状）。
 *
 * 钉三件事：busy 点击有提示不静默吞掉、发送落 NYCDESK 日志、隐私屏行 busy 时仍可点
 * （否则点击根本到不了 onPrivacyScreenTapped，日志与提示都是死代码）。
 */
class PrivacyDiagWiringTest {

    private val session = MainActivitySource.textOf("MainActivitySession.kt")
    private val main = MainActivitySource.textOf("MainActivity.kt")

    @Test
    fun busyPrivacyTapShowsNoticeInsteadOfSwallowing() {
        val tap = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.onPrivacyScreenTapped(",
            "internal fun MainActivity.sendPrivacyRequest(",
        )
        assertTrue(
            "busy 点击必须给提示，不能静默吞掉",
            tap.contains("showSessionNotice(\"上一个隐私屏请求还在等回应…\")"),
        )
        assertTrue(
            "只有确实在途（pending 非空）才弹提示；ack 抖动窗口吸收的点击不弹",
            tap.contains("remoteControl.pendingPrivacySeq != null"),
        )
    }

    @Test
    fun privacySendAndStateMachineLogThroughNycdTag() {
        val send = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.sendPrivacyRequest(",
            "internal fun MainActivity.onPrivacyBlockInputToggled(",
        )
        assertTrue("发送成功要打 privacy_send", send.contains("\"privacy_send seq=\""))
        assertTrue("发送日志 tag 必须是 NYCDESK", send.contains("\"NYCDESK\""))
        assertTrue(
            "RemoteControlState 必须接到 NYCDESK 日志出口",
            main.contains("log = { line -> Log.i(\"NYCDESK\", line) }"),
        )
        assertTrue(
            "ack 后抖动窗口必须启用",
            main.contains("ackGuardMs = RemoteControlState.PRIVACY_ACK_GUARD_MS"),
        )
    }

    @Test
    fun busyPrivacyRowStaysClickableForFeedback() {
        val apply = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.applyRemoteControlUi(",
            "internal fun MainActivity.applyUnlockUi(",
        )
        assertTrue(
            "隐私屏行 busy 时保持可点（否则点击到不了 handler）",
            apply.contains("setDockRowBusyClickable(SessionDock.ROW_PRIVACY, snapshot.privacyBusy)"),
        )
        assertFalse(
            "隐私屏行不能再用 setDockRowEnabled 关掉可点性",
            apply.contains("setDockRowEnabled(SessionDock.ROW_PRIVACY, !snapshot.privacyBusy)"),
        )
        assertTrue(
            "禁用本地键鼠行的禁用逻辑保持不变",
            apply.contains("setDockRowEnabled(SessionDock.ROW_PRIVACY_BLOCK_INPUT, !snapshot.privacyBusy)"),
        )
    }
}
