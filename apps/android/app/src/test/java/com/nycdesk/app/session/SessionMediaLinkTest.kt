package com.nycdesk.app.session

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 控制页媒体通道的发送端（[SessionMediaLink]）。
 *
 * 用户 2026-12-12 的现场：远端画面正常出、宿主日志里有 `camera_request` 与
 * `camera_state state=Streaming`，而手机上每点一次「摄像头」都弹「尚未连接，无法开关会话通道」。
 *
 * 根因不在会话状态机里 —— 它把「已连上」这件事判在**会话引用**上，而发送成功的返回值是
 * `null`，被 `session?.startCamera() ?: NOT_CONNECTED` 一起折成了「没连上」。所以这里钉死
 * 的产品事实只有一条：**会话在线时，一次成功的发送不许被报成「尚未连接」**；反过来，
 * 没有会话时也不许假装发得出去。
 *
 * 为什么用假 sender 而不是真 socket：这一层要钉的是「有没有会话」与「发送结果」两件事
 * 怎么分开，线上字节由 `SessionClient` 自己的用例负责。
 */
class SessionMediaLinkTest {

    /** 记录发了什么；每条默认 `null` = 已发出（与 `SessionClient` 同一条口径）。 */
    private class FakeSender : SessionMediaSender {
        val sent = mutableListOf<String>()
        var cameraStartResult: String? = null
        var cameraStopResult: String? = null
        var audioStartResult: String? = null
        var audioStopResult: String? = null
        var muteResult: String? = null

        override fun startCamera(): String? {
            sent += "camera_start"
            return cameraStartResult
        }

        override fun stopCamera(cameraId: String): String? {
            sent += "camera_stop:$cameraId"
            return cameraStopResult
        }

        override fun startAudio(): String? {
            sent += "audio_start"
            return audioStartResult
        }

        override fun stopAudio(audioId: String): String? {
            sent += "audio_stop:$audioId"
            return audioStopResult
        }

        override fun setHostAudioMuted(muted: Boolean, seq: Long): String? {
            sent += "host_audio:" + if (muted) "mute" else "unmute"
            return muteResult
        }
    }

    /** 控制页的发送端：媒体五条走 [SessionMediaLink]，画面与文件是本地动作（不参与这些断言）。 */
    private class MediaOnlyControlLink(private val media: SessionMediaLink) : ControlLink {
        override fun startDesktop(): String? = null

        override fun stopDesktop(): String? = null

        override fun startAudio(): String? = media.startAudio()

        override fun stopAudio(audioId: String): String? = media.stopAudio(audioId)

        override fun startCamera(): String? = media.startCamera()

        override fun stopCamera(cameraId: String): String? = media.stopCamera(cameraId)

        override fun setHostMute(muted: Boolean): String? = media.setHostMute(muted, 1L)

        override fun openFiles(): String? = null

        override fun closeFiles(): String? = null
    }

    /** 会话已连上、画面已出的那一刻：控制页落地，五条通道由用户逐条打开。 */
    private fun ready(): Triple<SessionControl, MediaOnlyControlLink, FakeSender> {
        val sender = FakeSender()
        val link = MediaOnlyControlLink(SessionMediaLink { sender })
        val control = SessionControl()
        control.onSessionReady(link)
        return Triple(control, link, sender)
    }

    @Test
    fun `会话在线：点摄像头发出请求，且不得被报成尚未连接`() {
        val (control, link, sender) = ready()

        val reason = control.toggleCamera(link)

        assertNull("会话在线时发送成功就是「已发出」，不许报尚未连接：$reason", reason)
        assertEquals(listOf("camera_start"), sender.sent)
        assertEquals(
            "请求已发出、回执还没到：按钮停在「关」，不许直接写成「开着」",
            LanePhase.OFF,
            control.lane(ControlLane.CAMERA).phase,
        )
        assertTrue(
            "灰态才带原因；「正在打开」不许冒充不可用",
            !control.lane(ControlLane.CAMERA).hint.contains(SessionControl.NOT_CONNECTED),
        )
    }

    @Test
    fun `宿主回 Streaming 之后按钮写「开」，再点一次发出的是 stop`() {
        val (control, link, sender) = ready()
        control.toggleCamera(link)

        control.switches.onState(
            MediaKind.CAMERA,
            "cam-1",
            MediaSwitch.STATE_STREAMING,
            "",
            "",
        )
        assertEquals(LanePhase.ON, control.lane(ControlLane.CAMERA).phase)

        val stopReason = control.toggleCamera(link)

        assertNull("关也是发送成功，同样不许报尚未连接：$stopReason", stopReason)
        assertEquals(listOf("camera_start", "camera_stop:cam-1"), sender.sent)
        assertEquals(LanePhase.OFF, control.lane(ControlLane.CAMERA).phase)
    }

    @Test
    fun `声音与静音同一条口径：发送成功不报尚未连接`() {
        val (control, link, sender) = ready()

        assertNull(control.toggleAudio(link))
        assertNull(control.toggleMute(link))

        assertEquals(listOf("audio_start", "host_audio:mute"), sender.sent)
        assertTrue(
            "静音不许因为一句假的「尚未连接」而变灰",
            control.lane(ControlLane.MUTE).hint != SessionControl.NOT_CONNECTED,
        )
    }

    @Test
    fun `没有会话才说尚未连接，而且一条都不发`() {
        val media = SessionMediaLink { null }

        assertEquals(SessionControl.NOT_CONNECTED, media.startCamera())
        assertEquals(SessionControl.NOT_CONNECTED, media.stopCamera("cam-1"))
        assertEquals(SessionControl.NOT_CONNECTED, media.startAudio())
        assertEquals(SessionControl.NOT_CONNECTED, media.stopAudio("mic-1"))
        assertEquals(SessionControl.NOT_CONNECTED, media.setHostMute(true, 1L))
    }

    @Test
    fun `发不出去的原因原样交给界面，不被替换成尚未连接`() {
        val sender = FakeSender()
        sender.cameraStartResult = "摄像头开关发送失败：写通道已断"
        val media = SessionMediaLink { sender }

        assertEquals("摄像头开关发送失败：写通道已断", media.startCamera())
    }
}
