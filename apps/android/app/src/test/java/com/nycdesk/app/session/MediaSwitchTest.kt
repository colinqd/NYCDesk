package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import org.junit.Assert.*
import org.junit.Test

/**
 * 摄像头 / 麦克风两个开关的状态机（用户 2026-12-05：「增加开关摄像头和声音的按钮」）。
 *
 * 这些断言守的是三件**产品**事实：
 *   1. 点一次**真的发了一条**消息，而且再点一次发的是「停」——不是把本地布尔量翻过来就算数；
 *   2. 状态只认被控端回来的 `camera_state` / `audio_state`：发了不等于开了，被拒不等于坏了；
 *   3. 每一种拒绝/失败都有自己的可执行文案（去对方机器开开关 / 关掉占用设备的程序 / 等版本）。
 *
 * 为什么用记录器而不是真 socket：这里要钉的是「界面点了之后发了什么、收到回执之后显示了什么」，
 * 而真链路的字节由 `SessionMediaStreamTest`（分流）与端到端验收各自负责。
 */
class MediaSwitchTest {

    private fun switches() = MediaSwitches()

    @Test
    fun `点一次开摄像头——发 camera_start 并进入等待，回执 Streaming 才算是开着`() {
        val s = switches()
        val link = RecordingMediaLink()
        assertNull("正常发送不该有提示语", s.toggleCamera(link))
        assertEquals(listOf("camera_start"), link.sent)
        assertEquals("发出后只能算「正在开」：没收到回执就说开着是猜", MediaPhase.STARTING, s.camera.phase)
        assertFalse(s.camera.isOn)
        // 回执：camera_state(Streaming) 带实际设备与参数。
        assertTrue(s.onState(MediaKind.CAMERA, "cam-1", "Streaming", "", ""))
        assertEquals(MediaPhase.ON, s.camera.phase)
        assertEquals("cam-1", s.camera.deviceId)
        assertTrue("开着的时候小字要能证明真的在来帧", s.camera.label().startsWith("相机"))
    }

    @Test
    fun `开着再点一次发的是 camera_stop，而且带的是回执里那台设备`() {
        val s = switches()
        val link = RecordingMediaLink()
        s.toggleCamera(link)
        s.onState(MediaKind.CAMERA, "cam-9", "Streaming", "", "")
        assertNull(s.toggleCamera(link))
        assertEquals("停的是被控端实际在推的那一台，不是我们猜的那一台", listOf("camera_stop:cam-9"), link.sent.drop(1))
        assertEquals(MediaPhase.OFF, s.camera.phase)
        s.onState(MediaKind.CAMERA, "cam-9", "Stopped", "", "")
        assertEquals(MediaPhase.OFF, s.camera.phase)
    }

    @Test
    fun `被控端拒绝时说明那是旧版本带开关，而不是只说失败`() {
        val s = switches()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        assertEquals(MediaPhase.DENIED, s.camera.phase)
        val hint = s.camera.hint()
        assertTrue(
            "本产品已经没有授权开关，被拒只可能是旧被控端：$hint",
            hint.contains("旧版本") && hint.contains("允许被控"),
        )
        assertFalse("被拒不是「再试一次」：文案里不许出现重试", s.camera.label().contains("…"))
    }

    @Test
    fun `被拒的文案不许指向已经删掉的授权开关`() {
        // 用户 2026-12-10：「摄像头、麦克风和输入三项全部默认开启。不设置关闭选项」。
        // 于是设置里的「媒体支持」小节与被控端页的「媒体授权」卡都整段删除了。
        // 文案再指向那个小节，用户会在自己的设置里翻一个不存在的开关 —— 这正是 2026-12-09
        // 那次「照着文案找不到开关，于是把功能记成坏了」的同一个坑，只是换了个位置。
        val camera = switches()
        camera.toggleCamera(RecordingMediaLink())
        camera.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        val cameraHint = camera.camera.hint()
        assertFalse("「媒体支持」小节已经删了：$cameraHint", cameraHint.contains("媒体支持"))
        assertFalse("旧文案指向一个不存在的开关位置", cameraHint.contains("被控端 → 直连"))
        assertTrue("要说出下一步是「在那台旧被控端上打开」：$cameraHint", cameraHint.contains("允许被控"))

        val audio = switches()
        audio.toggleAudio(RecordingMediaLink())
        audio.onState(MediaKind.AUDIO, "", "Denied", "AUDIO_DENIED", "")
        val audioHint = audio.audio.hint()
        assertFalse("「媒体支持」小节已经删了：$audioHint", audioHint.contains("媒体支持"))
        assertFalse("旧文案指向一个不存在的开关位置", audioHint.contains("被控端 → 直连"))
        assertTrue("要说出下一步是「在那台旧被控端上打开」：$audioHint", audioHint.contains("允许被控"))
    }

    @Test
    fun `被控端已允许但系统挡住时，文案不许说「被控端未允许」`() {
        // F3（2026-12-21 现场）：Windows 机器级隐私策略把摄像头关了，被控端自己的授权是开的
        // （camera_list.allowed=true），协议如实上报的也是 allowed=true + Denied。
        // 旧文案一律说「被控端未允许摄像头，请去电脑端设置打开」—— 用户照着去开，那个开关
        // 本来就是开的。两种成因的下一步动作不同，文案必须分开。
        val s = switches()
        s.onCameraList(true)
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        val hint = s.camera.hint()
        assertTrue("要指向那台电脑的系统设置：$hint", hint.contains("系统拒绝"))
        assertTrue("要说出 Windows 隐私设置：$hint", hint.contains("Windows 隐私设置"))
        assertFalse("被控端已经允许了，不许再说它没允许：$hint", hint.contains("未允许"))
        assertFalse("不许再指去本产品的媒体支持开关：$hint", hint.contains("媒体支持"))
    }

    @Test
    fun `没收到授权表时按保守说法——被控端未允许`() {
        // 旧被控端不推 camera_list：没有如实上报就不许猜「是系统挡的」，
        // 回到「未允许」这条可执行的出路（在那台旧被控端上打开开关）。
        val s = switches()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        val hint = s.camera.hint()
        assertTrue(hint, hint.contains("未允许"))
        assertTrue("要指出那是旧版本：$hint", hint.contains("旧版本"))
        assertFalse("没有授权表就不许断言是系统挡的：$hint", hint.contains("系统拒绝"))
    }

    @Test
    fun `会话结束忘掉授权表，下一场回到保守说法`() {
        // 授权表是这一场会话的事实：上一场 allowed=true，这一场还没收到 camera_list 时
        // 被拒，不许拿旧值去解释新会话（那会把「它没允许」说成「系统挡的」）。
        val s = switches()
        s.onCameraList(true)
        s.forgetHostAuthorization()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        assertTrue(s.camera.hint(), s.camera.hint().contains("未允许"))
    }

    @Test
    fun `会话开始那一刻不清授权表——camera_list 与 camera_state 抢时序会把真值抹掉`() {
        // camera_list 是会话建立时推的，camera_state 在它之后（同一条有序通道）。
        // 在 reset()（会话开始）里清，可能把刚收到的真值抹掉，F3 的归因就在这一场里静默失效。
        val s = switches()
        s.onCameraList(true)
        s.reset()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "", "Denied", "CAMERA_DENIED", "")
        assertTrue(
            "会话开始不该忘掉刚收到的授权：${s.camera.hint()}",
            s.camera.hint().contains("系统拒绝"),
        )
    }

    @Test
    fun `开着但没有数据时，界面说的是那一句而不是「已开」`() {
        // 2026-12-09 用户现场：点了摄像头/声音，状态是开着，屏幕上什么都没有。
        // 「已开」在这种情况下就是骗人 —— 必须让那一路能挂一句真实原因。
        val s = switches()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "cam-1", "Streaming", "", "")
        assertEquals(MediaPhase.ON, s.camera.phase)
        assertFalse("没挂问题时仍是「正在推送」", s.camera.hint().contains("没有画面"))

        s.camera.noteProblem("被控端已开摄像头，但 4 秒没有画面")
        assertTrue("挂上的问题要盖住「已开」那句：${s.camera.hint()}", s.camera.hint().contains("没有画面"))
        assertEquals("挂问题不改相位：流确实还开着，断流是另一件事", MediaPhase.ON, s.camera.phase)
        assertEquals("小字（读数）不受问题文案影响", "相机 已开", s.camera.label())

        s.camera.noteProblem("")
        assertFalse("问题消失后要回到正常那句", s.camera.hint().contains("没有画面"))
    }

    @Test
    fun `没有设备与被占用是两条不同的出路`() {
        val noDevice = switches()
        noDevice.toggleCamera(RecordingMediaLink())
        noDevice.onState(MediaKind.CAMERA, "", "Error", "CAMERA_NO_DEVICE", "")
        assertEquals(MediaPhase.ERROR, noDevice.camera.phase)
        assertTrue("没有设备要明说「换设备」：${noDevice.camera.hint()}", noDevice.camera.hint().contains("没有可用摄像头"))

        val busy = switches()
        busy.toggleCamera(RecordingMediaLink())
        busy.onState(MediaKind.CAMERA, "", "Error", "CAMERA_BUSY", "")
        assertTrue("被占用要明说「关掉占用它的程序」：${busy.camera.hint()}", busy.camera.hint().contains("占用"))
        assertTrue(
            "两条文案不许一样，否则用户分不出该做什么",
            noDevice.camera.hint() != busy.camera.hint(),
        )
    }

    @Test
    fun `发送本身失败时不假装在开——状态回到可再试的失败态并给出原因`() {
        val s = switches()
        val link = RecordingMediaLink(cameraStartResult = "尚未连接")
        assertEquals("尚未连接", s.toggleCamera(link))
        assertFalse("发都没发出去，不许显示「正在开」", s.camera.phase == MediaPhase.STARTING)
        assertTrue("失败原因要能被用户看到：${s.camera.hint()}", s.camera.hint().contains("尚未连接"))
    }

    @Test
    fun `声音开关这一版没有协议消息时，必须说清楚而不是静默`() {
        val s = switches()
        val link = RecordingMediaLink(audioStartResult = MediaSwitches.AUDIO_UNSUPPORTED)
        assertEquals(MediaSwitches.AUDIO_UNSUPPORTED, s.toggleAudio(link))
        assertEquals(listOf("audio_start"), link.sent)
        assertEquals(MediaPhase.UNSUPPORTED, s.audio.phase)
        val hint = s.audio.hint()
        assertTrue("要指出等哪条协议：$hint", hint.contains("NYCD-154") || hint.contains("schema_rev 24"))
    }

    @Test
    fun `声音打开之后同样只认回执`() {
        val s = switches()
        assertNull(s.toggleAudio(RecordingMediaLink()))
        assertEquals(MediaPhase.STARTING, s.audio.phase)
        assertTrue(s.onState(MediaKind.AUDIO, "mic-1", "Streaming", "", ""))
        assertEquals(MediaPhase.ON, s.audio.phase)
        assertEquals("mic-1", s.audio.deviceId)
        // 摄像头与麦克风是两条独立的流：打开其中一个不许改另一个的状态。
        assertEquals(MediaPhase.OFF, s.camera.phase)
    }

    @Test
    fun `迟到的旧回执不许把已经停掉的那一路改回「开着」`() {
        val s = switches()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "cam-1", "Streaming", "", "")
        s.toggleCamera(RecordingMediaLink())
        assertEquals(MediaPhase.OFF, s.camera.phase)
        // 停流之后来的那条 Streaming 是上一个回合的残影（通道乱序/重复），不许复活它。
        assertFalse("已停的流收到迟到 Streaming 必须被忽略", s.onState(MediaKind.CAMERA, "cam-1", "Streaming", "", ""))
        assertEquals(MediaPhase.OFF, s.camera.phase)
    }

    @Test
    fun `会话结束时两条都在发 stop（不许把远端设备留在别人机器上）`() {
        val s = switches()
        s.toggleCamera(RecordingMediaLink())
        s.onState(MediaKind.CAMERA, "cam-2", "Streaming", "", "")
        s.toggleAudio(RecordingMediaLink())
        s.onState(MediaKind.AUDIO, "mic-2", "Streaming", "", "")
        val link = RecordingMediaLink()
        s.stopAll(link)
        assertEquals("摄像头与麦克风都要停，且用回执里的设备 id", listOf("camera_stop:cam-2", "audio_stop:mic-2"), link.sent)
        assertEquals(MediaPhase.OFF, s.camera.phase)
        assertEquals(MediaPhase.OFF, s.audio.phase)
    }

    @Test
    fun `小字随状态变化，且三种状态不互相冒充`() {
        val s = switches()
        assertEquals("相机", s.camera.label())
        s.toggleCamera(RecordingMediaLink())
        assertEquals("相机…", s.camera.label())
        s.onState(MediaKind.CAMERA, "c", "Streaming", "", "")
        s.camera.setRate(12)
        assertEquals("相机 12/s", s.camera.label())
        s.onState(MediaKind.CAMERA, "c", "Stopped", "", "")
        assertEquals("相机", s.camera.label())
        assertEquals("声音", s.audio.label())
        assertNotNull(s.audio.hint())
    }
}
