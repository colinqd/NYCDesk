package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.*
import org.junit.Test

/**
 * 宿主重启后手机重连的接线（NYCD-344 观察 1）。
 *
 * 为什么读源码：`MainActivity` 的会话重连路径在 JVM 单测里建不出来（CREW：套件里不能建真
 * MainActivity，会毒 18 条无关 TLS 用例）。状态机本身由 `PictureSessionStateTest` 钉住；
 * 这里钉的是「Activity 真的把状态机接在了断开/重连/进画面这三条路上」，以及
 * `startVideoDecoder` 里那条 `cursor_shape_request(0)` 声明还在。
 */
class PictureReconnectWiringTest {
    private val mainActivity: String = MainActivitySource.text

    private fun section(start: String, end: String): String = MainActivitySource.section(start, end)

    private val session: String = MainActivitySource.textOf("MainActivitySession.kt")

    private val connect: String = MainActivitySource.textOf("MainActivityConnect.kt")

    private fun sessionSection(start: String, end: String): String =
        MainActivitySource.sectionIn(session, start, end)

    @Test
    fun sessionDropResetsDecoderAndCursorChannelState() {
        assertFalse(
            "旧的会话级布尔必须删掉（只在 leaveSession 清就是本缺陷）",
            mainActivity.contains("pictureDecoderStarted"),
        )
        val dropped = sessionSection("internal fun MainActivity.sessionDropped(", "internal fun MainActivity.applyEffects(")
        assertTrue(
            "断开时必须把「是否在画面页」交给状态机复位解码器",
            dropped.contains("pictureSession.onSessionDropped(inPictureUi)"),
        )
        assertTrue(
            "必须在 closeSessionResources 之前读画面页可见性",
            dropped.indexOf("pictureSession.onSessionDropped(") < dropped.indexOf("closeSessionResources()"),
        )
        val close = sessionSection("internal fun MainActivity.closeSessionResources()", "internal fun MainActivity.sessionDropped(")
        assertTrue("断开必须清空光标通道状态", close.contains("cursorChannel.reset()"))
        assertTrue("断开必须收起光标层", close.contains("cursorOverlay.show(null)"))
        assertTrue("断开必须复位已上屏帧 pts", close.contains("lastPresentedPtsUs = -1L"))
        val leave = sessionSection("internal fun MainActivity.leaveSession()", "internal fun MainActivity.acquireSessionWakeLock(")
        assertTrue("用户主动断开必须复位画面状态", leave.contains("pictureSession.onUserDisconnected()"))
    }

    @Test
    fun reconnectAutoResumesPictureAndRestartsDecoder() {
        val real = MainActivitySource.sectionIn(connect, "internal fun MainActivity.enterRealSession(", "internal fun MainActivity.enterSimulatedSession(")
        assertTrue(
            "会话建立必须问状态机要不要恢复画面",
            real.contains("val resumePicture = pictureSession.onSessionReady()"),
        )
        val attachAt = real.indexOf("attachSessionStreams()")
        val resumeAt = real.indexOf("if (resumePicture)")
        assertTrue(
            "恢复画面必须在 attachSessionStreams 之后（回调先挂上再发 cursor_shape_request）",
            attachAt >= 0 && resumeAt > attachAt,
        )
        val resumeBlock = real.substring(resumeAt).substringBefore("Toast.makeText")
        assertTrue("恢复画面必须走控制页同一条入口", resumeBlock.contains("sessionControl.toggleDesktop(controlLink)"))
        assertTrue("恢复画面后控制页状态要一起刷新", resumeBlock.contains("applyControlUi()"))

        val enter = sessionSection("internal fun MainActivity.enterPictureUi()", "internal fun MainActivity.leavePictureUi()")
        assertTrue("进画面必须由状态机决定是否起解码器", enter.contains("if (pictureSession.enterPicture())"))
        assertTrue("第一次进画面必须调 startVideoDecoder", enter.contains("startVideoDecoder()"))

        val video = MainActivitySource.textOf("MainActivityVideo.kt")
        val start = MainActivitySource.sectionIn(
            video,
            "internal fun MainActivity.startVideoDecoder(",
            "internal fun MainActivity.launchDecoder(",
        )
        assertTrue("startVideoDecoder 必须声明光标通道（shape_id=0）", start.contains("sess.requestCursorChannel()"))
        assertTrue("startVideoDecoder 必须留一行可验收的日志", start.contains("video_start cursor_channel=1"))

        assertFalse(
            "旧的只重挂解码器的半截修法必须删掉（它不发 cursor_shape_request）",
            mainActivity.contains("rebindVideoAfterReconnect"),
        )
        val control = sessionSection("internal fun MainActivity.enterControlUi()", "internal fun MainActivity.enterPictureUi()")
        assertTrue("控制页落地仍要 onSessionReady", control.contains("sessionControl.onSessionReady(controlLink)"))
    }

    @Test
    fun leavingPictureClearsAutoResumeIntent() {
        val leavePic = sessionSection("internal fun MainActivity.leavePictureUi()", "internal fun MainActivity.enterSessionUi()")
        assertTrue("退出画面必须清掉自动恢复意图", leavePic.contains("pictureSession.leavePicture()"))
    }

    @Test
    fun directReconnectFailureContinuesBackoffChain() {
        val fail = MainActivitySource.sectionIn(connect, "internal fun MainActivity.failDirectConnect(", "internal fun MainActivity.clearDirectIdentities(")
        assertTrue(
            "直连重连失败必须按白名单继续烧退避预算（宿主重启 2s 空白）",
            fail.contains("maybeAutoReconnect(\"重连失败\", fromFailure = true)"),
        )
        assertTrue("只在瞬时网络失败时重排", fail.contains("if (retriable && reconnectPolicy.attempts > 0)"))
        val start = MainActivitySource.sectionIn(connect, "internal fun MainActivity.startDirectConnect(", "internal fun MainActivity.askDirectIdentityConfirmation(")
        assertTrue("直连失败要把可重试性带出来", start.contains("outcome.retriable"))
    }
}
