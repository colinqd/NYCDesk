package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 底栏「录像」槽的录制态接线（NYCD-495）。
 *
 * 纯模型（[com.nycdesk.app.view.SessionDockTest]）钉住投影内容；这里钉住「投影只从
 * [RecorderHost] 的录制状态推、每次起停/封装回调都重画、转屏重建底栏后也重画」。
 * 不建真 MainActivity（同 [ControllerPageTest]）。
 */
class RecordButtonWiringTest {

    private val recorder = MainActivitySource.textOf("capture/RecorderHost.kt")
    private val dock = MainActivitySource.textOf("MainActivityDock.kt")
    private val session = MainActivitySource.textOf("MainActivitySession.kt")
    private val mainActivity = MainActivitySource.text

    @Test
    fun screenRecorderIsTheSingleStateSourceAndRendersEveryTransition() {
        val toggle = MainActivitySource.sectionIn(recorder, "fun toggleScreen()", "fun toggleCamera()")
        val start = toggle.substringAfter("screen = H264Mp4Recorder(")
        assertTrue(
            "启动成功后必须按录制状态重画录像槽",
            start.substringBefore("host.toast(\"开始录制远端桌面\"").contains("renderScreenRecord()"),
        )
        val stop = toggle.substringAfter("current.stop()").substringBefore("return")
        assertTrue("点停止后必须立刻重画录像槽回空闲", stop.contains("renderScreenRecord()"))
        val callback = toggle.substringAfter("host.postUi {").substringBefore("if (error != null)")
        assertTrue(
            "封装回调清空录制器后必须重画录像槽",
            callback.contains("screen = null") && callback.contains("renderScreenRecord()"),
        )
        assertTrue(
            "投影只读录制器状态（单一状态源）",
            recorder.contains("host.renderScreenRecord(SessionDock.recordUi(screen?.isFinalizing == false))"),
        )
        assertFalse("界面层不许另存一份桌面录制状态", mainActivity.contains("screenRecording") || mainActivity.contains("isScreenRecording"))
    }

    @Test
    fun dockSlotDrawsProjectionAndRefreshesOnStateRefresh() {
        val apply = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.applyScreenRecordUi(",
            "internal fun MainActivity.setSlotActive(",
        )
        assertTrue("图标取自投影", apply.contains("setImageResource(iconRes(ui.icon))"))
        assertTrue("颜色取自投影", apply.contains("setColorFilter(ui.colorArgb"))
        assertTrue("读屏说明取自投影", apply.contains("slot.contentDescription = ui.description"))
        val update = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.updateDockStates(",
            "internal fun MainActivity.applyScreenRecordUi(",
        )
        assertTrue("转屏重建底栏/状态刷新后必须重投影录像槽", update.contains("recorderHost.renderScreenRecord()"))
        assertTrue(
            "Activity 把宿主回调接到槽位渲染",
            mainActivity.contains("override fun renderScreenRecord(ui: SessionDock.RecordUi) = applyScreenRecordUi(ui)"),
        )
        val dispatch = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.onDockSlotTapped(",
            "internal fun MainActivity.applyOverlay(",
        )
        assertTrue("底栏录像槽是唯一桌面录屏入口", dispatch.contains("SessionDock.RECORD -> toggleScreenRecording()"))
    }

    @Test
    fun sessionEndAndForegroundResumeKeepTheSlotConsistent() {
        val close = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.closeSessionResources()",
            "internal fun MainActivity.sessionDropped(",
        )
        assertTrue("会话断开（断线/主动断开）必须收尾桌面录屏并让录像槽回空闲", close.contains("recorderHost.stopScreen()"))
        val stopScreen = MainActivitySource.sectionIn(recorder, "fun stopScreen()", "fun renderCameraRecord()")
        assertTrue("stopScreen 必须停录制器并重画录像槽", stopScreen.contains("screen?.stop()") && stopScreen.contains("renderScreenRecord()"))
        val resume = MainActivitySource.sectionIn(
            mainActivity,
            "override fun onResume()",
            "internal val cameraWatchHandler",
        )
        assertTrue("切后台回来必须按录制状态重投影录像槽", resume.contains("recorderHost.renderScreenRecord()"))
    }
}
