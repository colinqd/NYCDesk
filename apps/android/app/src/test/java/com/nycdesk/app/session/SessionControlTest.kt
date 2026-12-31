package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import com.nycdesk.app.protocol.HostAudioMsg
import org.junit.Assert.*
import org.junit.Test

/**
 * 会话控制页的五条通道（COL-267）。
 *
 * 用户原话：「需要在主控端页面（不是在远控画面），增加单独的远程桌面、声音、摄像头、静音
 * 按钮」「需要连接后不直接进入远程桌面，我点击按钮后再进入」「在不进入远程桌面的情况下，
 * 我可以单独开关远程电脑的声音（mic）、摄像头、静音」，同日追加「文件互传」作为第五个按钮。
 *
 * 这些断言守的是**每一条通道只动自己**：
 *   * 连上之后一条消息都不发（画面也不进，视频解码不起）；
 *   * 只点哪一条，记录里就只有那一条的消息 —— 多发的任何一条都是「牵连」，不是「顺手」；
 *   * 灰态必须带一句能照着做的原因（对端不支持 / 被拒 / 未连接），不许停在「正在…」。
 *
 * 为什么用记录器而不是真 socket：这里要钉的是「点了什么 → 发了什么 → 回执之后显示什么」。
 * 线上字节由 `SessionClient` 那一层自己的用例负责。
 */
class SessionControlTest {

    /** 五条通道各发了什么；媒体四条与静音沿用共享夹具，画面与文件是本用例独有的两条。 */
    private class RecordingLink : RecordingMediaLink(), ControlLink {
        var desktopStartResult: String? = null
        var desktopStopResult: String? = null
        var filesOpenResult: String? = null

        override fun startDesktop(): String? {
            sent += "desktop_start"
            return desktopStartResult
        }

        override fun stopDesktop(): String? {
            sent += "desktop_stop"
            return desktopStopResult
        }

        override fun setHostMute(muted: Boolean): String? {
            sent += "host_audio:" + if (muted) "mute" else "unmute"
            return muteResult
        }

        override fun openFiles(): String? {
            sent += "files_open"
            return filesOpenResult
        }
    }

    /**
     * 连上并停在控制页的起点（各用例的共同夹具）。
     *
     * 夹具走**生产代码的那一个入口**（`onSessionReady(link)`）：连接流程也是拿着同一个 link
     * 落地的，夹具另走一条「不带 link」的路，就会漏掉「连上时顺手发了什么」这一类缺陷。
     */
    private fun ready(): Pair<SessionControl, RecordingLink> {
        val control = SessionControl()
        val link = RecordingLink()
        control.onSessionReady(link)
        return control to link
    }

    private fun SessionControl.phase(lane: ControlLane): LanePhase = lane(lane).phase

    @Test
    fun `① 连上后停在控制页：五条全关且一条消息都不发（画面不进、解码器不起）`() {
        val (control, link) = ready()
        assertEquals("连上不等于开了任何一条", emptyList<String>(), link.sent)
        assertFalse("连上后不许自动进画面", control.desktopOn)
        assertFalse(control.filesOpen)
        assertEquals(
            "五条通道默认全关，顺序固定",
            listOf(
                ControlLane.DESKTOP,
                ControlLane.AUDIO,
                ControlLane.CAMERA,
                ControlLane.MUTE,
                ControlLane.FILE,
            ),
            ControlLane.values().map { control.lane(it).lane },
        )
        assertEquals(LanePhase.OFF, control.phase(ControlLane.DESKTOP))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.CAMERA))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.FILE))
    }

    @Test
    fun `② 只点声音：只发 audio_start，没有画面摄像头静音文件的消息`() {
        val (control, link) = ready()
        assertNull(control.toggleAudio(link))
        assertEquals(listOf("audio_start"), link.sent)
        assertFalse("开声音不许连带进画面", control.desktopOn)
        assertFalse(control.filesOpen)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.DESKTOP))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.CAMERA))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
    }

    @Test
    fun `③ 只点摄像头：只发 camera_start，其它四条不动`() {
        val (control, link) = ready()
        assertNull(control.toggleCamera(link))
        assertEquals(listOf("camera_start"), link.sent)
        assertFalse(control.desktopOn)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.DESKTOP))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.FILE))
    }

    @Test
    fun `④ 只点静音：只发 host_audio，回执之前不改真值`() {
        val (control, link) = ready()
        assertNull(control.toggleMute(link))
        assertEquals(listOf("host_audio:mute"), link.sent)
        assertFalse("发出请求不等于已静音", control.hostMuted == true)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
        assertTrue(control.lane(ControlLane.MUTE).hint.contains("正在请求静音"))

        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "")
        assertEquals(LanePhase.ON, control.phase(ControlLane.MUTE))

        link.sent.clear()
        assertNull(control.toggleMute(link))
        assertEquals("再点一次发的是取消静音", listOf("host_audio:unmute"), link.sent)
        assertFalse(control.desktopOn)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.DESKTOP))
    }

    @Test
    fun `⑤ 点远程桌面：只开画面，其它三条现有状态一个都不变`() {
        val (control, link) = ready()
        control.toggleAudio(link)
        control.switches.onState(MediaKind.AUDIO, "mic-1", MediaSwitch.STATE_STREAMING, "", "")
        control.toggleCamera(link)
        control.switches.onState(MediaKind.CAMERA, "cam-1", MediaSwitch.STATE_STREAMING, "", "")
        control.toggleMute(link)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "")

        link.sent.clear()
        assertNull(control.toggleDesktop(link))
        assertEquals("进画面只起视频这一路", listOf("desktop_start"), link.sent)
        assertTrue(control.desktopOn)
        assertEquals(LanePhase.ON, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.ON, control.phase(ControlLane.CAMERA))
        assertEquals(LanePhase.ON, control.phase(ControlLane.MUTE))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.FILE))
    }

    @Test
    fun `⑥ 对端回不支持：静音按钮变灰且写明具体原因，不转圈`() {
        val (control, link) = ready()
        control.toggleMute(link)
        control.onHostAudioState(
            ok = false,
            muted = false,
            errorCode = HostAudioMsg.ERROR_UNSUPPORTED,
            message = "",
        )
        val lane = control.lane(ControlLane.MUTE)
        assertEquals("能力缺失必须是灰态", LanePhase.UNAVAILABLE, lane.phase)
        assertTrue("原因必须具体", lane.hint.contains("没有实现外放静音"))
        assertTrue("原因里带着对端的错误码", lane.hint.contains(HostAudioMsg.ERROR_UNSUPPORTED))
        assertFalse("不许停在「正在请求」", lane.hint.contains("正在请求"))

        link.sent.clear()
        assertEquals("灰态再点只回原因、不再发消息", lane.hint, control.toggleMute(link))
        assertEquals(emptyList<String>(), link.sent)
    }

    @Test
    fun `⑥b 对端回失败：原因里带对端那句话`() {
        val (control, link) = ready()
        control.toggleMute(link)
        control.onHostAudioState(
            ok = false,
            muted = false,
            errorCode = HostAudioMsg.ERROR_FAILED,
            message = "音频端点已丢失",
        )
        val lane = control.lane(ControlLane.MUTE)
        assertEquals(LanePhase.UNAVAILABLE, lane.phase)
        assertTrue(lane.hint.contains(HostAudioMsg.ERROR_FAILED))
        assertTrue(lane.hint.contains("音频端点已丢失"))
    }

    @Test
    fun `⑦ 退出画面回控制页：会话未断，四态保持，退出时不发任何 stop`() {
        val (control, link) = ready()
        control.toggleAudio(link)
        control.switches.onState(MediaKind.AUDIO, "mic-1", MediaSwitch.STATE_STREAMING, "", "")
        control.toggleMute(link)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "")
        control.toggleDesktop(link)

        link.sent.clear()
        assertNull(control.toggleDesktop(link))
        assertEquals("退出画面只停视频这一路", listOf("desktop_stop"), link.sent)
        assertFalse(control.desktopOn)
        assertTrue("会话仍然在线", control.live)
        assertEquals(LanePhase.ON, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.ON, control.phase(ControlLane.MUTE))
        assertEquals("回到控制页而不是首页", LanePhase.OFF, control.phase(ControlLane.DESKTOP))
    }

    @Test
    fun `⑧ 只点文件互传：只开文件管理页，没有画面音频摄像头静音的消息`() {
        val (control, link) = ready()
        assertNull(control.openFiles(link))
        assertEquals(listOf("files_open"), link.sent)
        assertTrue(control.filesOpen)
        assertFalse("文件管理页不许先进画面", control.desktopOn)
        assertEquals(LanePhase.ON, control.phase(ControlLane.FILE))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.CAMERA))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
    }

    @Test
    fun `文件入口不是 toggle：页面开着再点不重发，关页后状态跟着回到关`() {
        val (control, link) = ready()
        assertNull(control.openFiles(link))
        assertNull("页面开着再点一次不重复发（不是「再点一次关闭」）", control.openFiles(link))
        assertEquals(listOf("files_open"), link.sent)

        // 页面被返回键/关闭按钮关掉：界面回写 onClosed，状态必须跟着回到关。
        control.files.onClosed()
        assertFalse("关页后 filesOpen 必须回到 false（旧实现停在 true）", control.filesOpen)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.FILE))

        // 再点一次（整行点击）重新打开：重新发一次 openFiles。
        assertNull(control.openFiles(link))
        assertEquals(listOf("files_open", "files_open"), link.sent)
        assertTrue(control.filesOpen)
    }

    @Test
    fun `页面打开由页面生命周期回写：onOpened 置真，会话结束复位`() {
        val (control, link) = ready()
        control.files.onOpened()
        assertTrue(control.filesOpen)
        assertEquals(LanePhase.ON, control.phase(ControlLane.FILE))
        control.onSessionEnded(link)
        assertFalse("会话结束清掉文件页状态", control.filesOpen)
        assertEquals("会话结束后这一路回到灰态（尚未连接）", LanePhase.UNAVAILABLE, control.phase(ControlLane.FILE))
    }

    @Test
    fun `⑨ 对端不支持文件：按钮灰态 + 原因，点了也不再发`() {
        val (control, link) = ready()
        val reason = "对端未开启文件互传（被控端没有 --allow-file-transfer）"
        control.onFileRejected(reason)
        val lane = control.lane(ControlLane.FILE)
        assertEquals(LanePhase.UNAVAILABLE, lane.phase)
        assertEquals(reason, lane.hint)
        assertEquals("灰态点了只回原因", reason, control.openFiles(link))
        assertEquals(emptyList<String>(), link.sent)
    }

    @Test
    fun `上一场留下的画面在落地时收掉：只发 desktop_stop`() {
        val control = SessionControl()
        control.onSessionReady()
        val link = RecordingLink()
        control.toggleDesktop(link)
        link.sent.clear()
        control.onSessionReady(link)
        assertEquals(listOf("desktop_stop"), link.sent)
        assertFalse("新会话落地在控制页", control.desktopOn)
    }

    @Test
    fun `发送失败当场灰态：不许留在「正在开」`() {
        val (control, link) = ready()
        link.cameraStartResult = "摄像头开关发送失败：通道已断"
        assertTrue(control.toggleCamera(link)!!.contains("通道已断"))
        assertEquals(LanePhase.UNAVAILABLE, control.phase(ControlLane.CAMERA))
        assertTrue(control.lane(ControlLane.CAMERA).hint.contains("通道已断"))
    }

    @Test
    fun `没连上时五条都是灰态且一条消息都不发`() {
        val control = SessionControl()
        val link = RecordingLink()
        ControlLane.values().forEach { assertEquals(LanePhase.UNAVAILABLE, control.lane(it).phase) }
        assertTrue(control.toggleDesktop(link)!!.contains("尚未连接"))
        assertTrue(control.toggleAudio(link)!!.contains("尚未连接"))
        assertTrue(control.toggleCamera(link)!!.contains("尚未连接"))
        assertTrue(control.toggleMute(link)!!.contains("尚未连接"))
        assertTrue(control.openFiles(link)!!.contains("尚未连接"))
        assertEquals(emptyList<String>(), link.sent)
    }

    @Test
    fun `会话结束：五条回到灰态，上一场的开不带进下一场`() {
        val (control, link) = ready()
        control.toggleAudio(link)
        control.switches.onState(MediaKind.AUDIO, "mic-1", MediaSwitch.STATE_STREAMING, "", "")
        control.toggleDesktop(link)
        control.onSessionEnded()
        control.onSessionReady(link)
        assertFalse(control.desktopOn)
        assertEquals(LanePhase.OFF, control.phase(ControlLane.AUDIO))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.CAMERA))
        assertEquals(LanePhase.OFF, control.phase(ControlLane.MUTE))
    }

    @Test
    fun `隐私屏静音联动：默认开，开屏静音，关屏只恢复本端联动的那一次`() {
        val (control, link) = ready()
        assertTrue("联动开关默认开", control.muteLink.enabled)
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "")
        link.sent.clear()

        control.muteLink.onPrivacyScreenState(true, link)
        assertEquals(listOf("host_audio:mute"), link.sent)
        assertTrue(control.muteLink.owned)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "", link = link)
        assertEquals("被控端扬声器已静音", control.muteLink.statusText())

        link.sent.clear()
        control.muteLink.onPrivacyScreenState(false, link)
        assertEquals("关隐私屏恢复本端联动静音", listOf("host_audio:unmute"), link.sent)
        assertFalse(control.muteLink.owned)
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "", link = link)
        assertEquals("被控端扬声器未静音", control.muteLink.statusText())
    }

    @Test
    fun `隐私屏静音联动：被控端本来就静音时不动，关屏也不去取消`() {
        val (control, link) = ready()
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "")
        link.sent.clear()
        control.muteLink.onPrivacyScreenState(true, link)
        assertTrue("本来已静音：一条消息都不发", link.sent.isEmpty())
        assertFalse(control.muteLink.owned)
        control.muteLink.onPrivacyScreenState(false, link)
        assertTrue("不是本端静音的，关屏不许取消", link.sent.isEmpty())
    }

    @Test
    fun `隐私屏静音联动：还没收到状态时先等回执，收到未静音再补发 Mute`() {
        val (control, link) = ready()
        control.muteLink.onPrivacyScreenState(true, link)
        assertTrue("状态未知不许盲发", link.sent.isEmpty())
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "", link = link)
        assertEquals(listOf("host_audio:mute"), link.sent)
        assertTrue(control.muteLink.owned)
    }

    @Test
    fun `隐私屏静音联动：状态未知时先到的是已静音，就不再发 Mute`() {
        val (control, link) = ready()
        control.muteLink.onPrivacyScreenState(true, link)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "", link = link)
        assertTrue(link.sent.isEmpty())
        assertFalse(control.muteLink.owned)
    }

    @Test
    fun `隐私屏静音联动：隐私屏还开着时用户手动取消静音，关屏不再补发 Unmute`() {
        val (control, link) = ready()
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "")
        control.muteLink.onPrivacyScreenState(true, link)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "", link = link)
        link.sent.clear()
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "", link = link)
        assertFalse("用户手动取消后不再算本端联动", control.muteLink.owned)
        control.muteLink.onPrivacyScreenState(false, link)
        assertTrue(link.sent.isEmpty())
    }

    @Test
    fun `隐私屏静音联动：会话结束前恢复本端联动静音，新会话重置`() {
        val (control, link) = ready()
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "")
        control.muteLink.onPrivacyScreenState(true, link)
        link.sent.clear()
        control.onSessionEnded(link)
        assertEquals("断开前恢复本端联动静音", listOf("host_audio:unmute"), link.sent)
        assertFalse(control.muteLink.owned)
        control.onSessionReady(link)
        link.sent.clear()
        control.muteLink.onPrivacyScreenState(false, link)
        assertTrue("上一场的隐私屏状态不带进新会话", link.sent.isEmpty())
        assertTrue(control.muteLink.enabled)
    }

    @Test
    fun `隐私屏静音联动：关掉开关立刻恢复，重开时隐私屏还开着就再静音`() {
        val (control, link) = ready()
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "")
        control.muteLink.onPrivacyScreenState(true, link)
        control.onHostAudioState(ok = true, muted = true, errorCode = "", message = "", link = link)
        link.sent.clear()
        control.muteLink.setEnabled(false, link)
        assertEquals(listOf("host_audio:unmute"), link.sent)
        assertFalse(control.muteLink.enabled)
        control.onHostAudioState(ok = true, muted = false, errorCode = "", message = "", link = link)
        link.sent.clear()
        control.muteLink.setEnabled(true, link)
        assertEquals("隐私屏还开着：重开联动再静音", listOf("host_audio:mute"), link.sent)
    }
}
