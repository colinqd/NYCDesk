package com.nycdesk.app.net.host

import com.nycdesk.app.input.NormalizedPoint
import com.nycdesk.app.media.VideoFrameAssembler
import com.nycdesk.app.net.ClipboardBackend
import com.nycdesk.app.net.FakeClipboardBackend
import com.nycdesk.app.net.SessionClient
import com.nycdesk.app.protocol.AudioMsg
import com.nycdesk.app.protocol.ClipboardMsg
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.Msg
import org.junit.After
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch

/**
 * 被控会话的**跨端**验收：主控端用 App 里真正的 [SessionClient] 连真的 TLS 端口，
 * 跑真的 SRP，收真的媒体分片，发真的输入帧。
 *
 * 假的东西只有两处：帧源（[FakeFrameSource]）与注入端（[RecordingInputSink]）。
 * 这正是规格要的"先用假帧源/假注入跑通整条会话"——协议、证书、线程、端口都是生产路径。
 *
 * 证据口径：TLS 版本与 pin 从**客户端会话对象**读，不从服务端参数自证；
 * 输入断言看注入端**收到了什么**，不看宿主自己的计数。
 */
class HostSessionTest {

    private val clients = ArrayList<SessionClient>()
    private val rigs = ArrayList<HostRig>()

    @After
    fun tearDown() {
        clients.forEach { runCatching { it.close() } }
        rigs.forEach { runCatching { it.close() } }
        clients.clear()
        rigs.clear()
    }

    private fun rig(
        allowCamera: Boolean = false,
        allowMicrophone: Boolean = false,
        inputReady: Boolean = true,
        clipboardBackend: ClipboardBackend? = null,
    ): HostRig = HostRig(
        allowCamera = allowCamera,
        allowMicrophone = allowMicrophone,
        inputReady = inputReady,
        clipboardBackend = clipboardBackend,
    ).also { rigs += it }

    private fun connect(host: HostRig, pairingCode: String = host.code): SessionClient =
        host.connect(pairingCode = pairingCode).also { clients += it }

    @Test
    fun `真 TLS1_3 + 真 SRP 建立会话，客户端读到的 pin 与被控端一致`() {
        val host = rig()
        host.start()
        val client = connect(host)

        assertEquals("会话必须协商到 TLS 1.3", "TLSv1.3", client.negotiatedProtocol)
        assertEquals(
            "客户端看到的叶子 SPKI pin 必须就是被控端显示的那个指纹",
            host.listener.fingerprint,
            client.verifiedPin,
        )

        val outcome = client.srpHandshake("ABCD2345", timeoutMs = 6_000)
        assertTrue("正确配对码必须通过，实际 $outcome", outcome is SessionClient.SrpResult.Ok)
        assertTrue("被控端必须报告已连接", await(host.listener.connected))
        assertEquals("TLSv1.3 已协商", "TLSv1.3", client.negotiatedProtocol)
    }

    @Test
    fun `配对码错误时明确拒绝且监听继续可用`() {
        val host = rig()
        host.start()
        val bad = connect(host, pairingCode = "ZZZZ-2345")

        val outcome = bad.srpHandshake("ZZZZ2345", timeoutMs = 6_000)
        assertTrue("错误配对码必须失败", outcome is SessionClient.SrpResult.Failed)
        assertTrue(
            "失败原因必须是 AUTH_FAILED，不能洗成超时：$outcome",
            (outcome as SessionClient.SrpResult.Failed).reason.contains("AUTH_FAILED"),
        )
        assertTrue("被控端必须报告这次连接被拒", await(host.listener.rejected))
        assertTrue("一次拒绝不许停掉监听", host.session.isRunning)

        // 监听还在：换一个正确码的连接必须能走通。
        val good = connect(host)
        assertTrue(good.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(await(host.listener.connected))
    }

    /**
     * F-09：慢握手（连上 TCP 却不发 ClientHello）不得阻塞第二个主控端。
     *
     * 旧实现 accept 线程同步 serve(client)，HostTls.handshake 最长 10s；未认证连接占住
     * 握手就能让合法主控端在 backlog 里等到超时。
     */
    @Test
    fun `慢握手占住连接时第二个主控端仍能连上`() {
        val host = rig()
        host.start()
        val slow = java.net.Socket("127.0.0.1", host.listener.port)
        try {
            // 先让 accept 线程接到这条只建 TCP 的连接（不发 ClientHello）。
            Thread.sleep(200)
            val client = host.connect(timeoutMs = 2_500)
            clients += client
            val outcome = client.srpHandshake("ABCD2345", timeoutMs = 3_000)
            assertTrue("慢握手不得阻塞第二个主控端，实际 $outcome", outcome is SessionClient.SrpResult.Ok)
            assertTrue(await(host.listener.connected))
        } finally {
            slow.close()
        }
    }

    /**
     * F-09 的另一半：并发 accept 之后单会话语义仍要守住 —— 已有会话时第二条连接明确被拒，
     * 不许两条会话并发写同一套 frames/input。
     */
    @Test
    fun `已有会话时第二条连接被明确拒绝而不是并发写同一套状态`() {
        val host = rig()
        host.start()
        val first = connect(host)
        assertTrue(first.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(await(host.listener.connected))

        val second = connect(host)
        val outcome = second.srpHandshake("ABCD2345", 6_000)
        assertTrue("第二条会话必须失败，实际 $outcome", outcome is SessionClient.SrpResult.Failed)
        assertTrue(
            "失败原因必须说清是已有会话：$outcome",
            (outcome as SessionClient.SrpResult.Failed).reason.contains("SESSION_BUSY"),
        )
        assertTrue("第一条会话必须不受影响", host.session.isRunning)
    }

    @Test
    fun `没有配对码时构造就失败，不留一个能监听的半成品`() {
        assertThrows(HostSessionException::class.java) {
            HostSession(
                config = HostSession.Config(port = 0, pairCode = ""),
                identity = HostTestCerts.ec,
                frames = FakeFrameSource(),
                input = RecordingInputSink(),
                listener = HostListener(),
            )
        }
        assertThrows(HostSessionException::class.java) {
            HostSession(
                config = HostSession.Config(port = 0, pairCode = "ABC"),
                identity = HostTestCerts.ec,
                frames = FakeFrameSource(),
                input = RecordingInputSink(),
                listener = HostListener(),
            )
        }
    }

    @Test
    fun `编出一帧就下发一帧，客户端组帧后内容逐字节相同`() {
        val host = rig()
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        val received = CountDownLatch(1)
        var complete: VideoFrameAssembler.CompleteFrame? = null
        client.onFrame = {
            complete = it
            received.countDown()
        }
        client.startEchoLoop({ }, { })
        val frame = sampleFrame(size = 3_000, keyframe = true)
        host.frames.emit(frame)

        assertTrue("客户端必须收到一帧", await(received))
        val got = complete!!
        assertArrayEquals(frame.data, got.annexB)
        assertTrue(got.keyframe)
        assertEquals(0, got.streamId)
    }

    @Test
    fun `input 帧落到假注入端：坐标、按钮、按键、滚轮、releaseAll`() {
        val host = rig()
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        client.sendPoint(NormalizedPoint(5000, 2500))
        assertTrue(
            "注入端必须收到移动",
            waitUntil { host.sink.pointers.isNotEmpty() },
        )
        val move = host.sink.pointers.first()
        assertEquals(HostInput.ACTION_MOVE, move.action)
        assertEquals(0.5f, move.x, 0.0001f)
        assertEquals(0.25f, move.y, 0.0001f)

        client.sendClick(NormalizedPoint(2500, 7500), Msg.BUTTON_LEFT, true)
        assertTrue(
            "注入端必须收到按下",
            waitUntil { host.sink.pointers.any { it.action == HostInput.ACTION_DOWN } },
        )
        val down = host.sink.pointers.first { it.action == HostInput.ACTION_DOWN }
        assertEquals(HostInput.BUTTON_LEFT, down.button)
        assertEquals(0.25f, down.x, 0.0001f)
        assertEquals(0.75f, down.y, 0.0001f)

        client.sendKey(30, true)
        assertTrue("注入端必须收到按键", waitUntil { host.sink.keys.any { it.action == HostInput.KEY_DOWN } })
        assertEquals(30, host.sink.keys.first { it.action == HostInput.KEY_DOWN }.keysym)

        client.sendWheel(-120)
        assertTrue("注入端必须收到滚轮", waitUntil { host.sink.wheels.isNotEmpty() })
        assertEquals(0 to -120, host.sink.wheels.first())

        val before = host.sink.releaseAlls
        client.sendRelease()
        assertTrue("releaseAll 必须落地", waitUntil { host.sink.releaseAlls > before })
    }

    @Test
    fun `注入后端不可用时输入被拒且一条都不落地`() {
        val host = rig(inputReady = false)
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        client.sendPoint(NormalizedPoint(5000, 2500))
        client.sendClick(NormalizedPoint(5000, 2500), Msg.BUTTON_LEFT, true)

        assertTrue(
            "无障碍没开时，主控端发来的输入必须被拒绝并计数（实际 ${host.session.inputRejected}）",
            waitUntil { host.session.inputRejected >= 2 },
        )
        assertTrue("不可用就不许调用注入端：${host.sink.pointers}", host.sink.pointers.isEmpty())
        assertTrue("会话本身不受影响（拒绝的是输入，不是连接）", host.session.isRunning)
    }

    @Test
    fun `摄像头与麦克风未授权时明确回 Denied 与错误码`() {
        val host = rig(allowCamera = false, allowMicrophone = false)
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        val echoes = CopyOnWriteArrayList<String>()
        client.startEchoLoop({ echoes += it }, { })

        client.startCamera()
        assertTrue(
            "未授权时主控端必须看到 CAMERA_DENIED",
            waitUntil { echoes.any { it.contains("CAMERA_DENIED") } },
        )

        client.startAudio()
        assertTrue(
            "未授权时主控端必须看到 AUDIO_DENIED",
            waitUntil { echoes.any { it.contains("AUDIO_DENIED") } },
        )
    }

    @Test
    fun `被控端 audio_state 三态都带齐数值字段，native 判别器才能收`() {
        val numericKeys = listOf("sample_rate", "channels", "kbps", "frame_ms")
        fun parsedEchoes(echoes: List<String>): List<Map<*, *>> = echoes.mapNotNull { line ->
            runCatching { Json.parse(line) as? Map<*, *> }.getOrNull()
        }

        // ① 未授权：Denied
        val deniedHost = rig(allowMicrophone = false)
        deniedHost.start()
        val deniedClient = connect(deniedHost)
        assertTrue(deniedClient.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { deniedHost.frames.started })
        val deniedEchoes = CopyOnWriteArrayList<String>()
        deniedClient.startEchoLoop({ deniedEchoes += it }, { })

        deniedClient.startAudio()
        assertTrue(
            "未授权时主控端必须看到 AUDIO_DENIED",
            waitUntil { deniedEchoes.any { it.contains("AUDIO_DENIED") } },
        )
        val deniedMatches = parsedEchoes(deniedEchoes)
            .filter { it["state"] == "Denied" && it["error_code"] == "AUDIO_DENIED" }
        assertTrue("Denied 的 audio_state 必须是可解析 JSON 对象；收到：$deniedEchoes", deniedMatches.isNotEmpty())
        val denied = deniedMatches.first()
        assertAudioStateHasNumericKeys(denied, numericKeys)
        assertNotNull(
            "Denied 的 audio_state 必须被自家判别器认出（与 native 同判据）",
            AudioMsg.parseState(Json.stringify(denied)),
        )

        // ② 停止：Stopped
        val beforeStop = deniedEchoes.size
        deniedClient.stopAudio("")
        assertTrue(
            "audio_stop 必须回一条 Stopped 的 audio_state",
            waitUntil {
                parsedEchoes(deniedEchoes.drop(beforeStop)).any {
                    it["state"] == "Stopped" && it["audio_id"] == "default"
                }
            },
        )
        val stoppedMatches = parsedEchoes(deniedEchoes.drop(beforeStop))
            .filter { it["state"] == "Stopped" && it["audio_id"] == "default" }
        assertTrue(
            "Stopped 的 audio_state 必须可解析；收到：${deniedEchoes.drop(beforeStop)}",
            stoppedMatches.isNotEmpty(),
        )
        val stopped = stoppedMatches.first()
        assertAudioStateHasNumericKeys(stopped, numericKeys)

        // ③ 允许了但本端没有音频编码器：Error
        val errorHost = rig(allowMicrophone = true)
        errorHost.start()
        val errorClient = connect(errorHost)
        assertTrue(errorClient.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { errorHost.frames.started })
        val errorEchoes = CopyOnWriteArrayList<String>()
        errorClient.startEchoLoop({ errorEchoes += it }, { })
        errorClient.startAudio()
        assertTrue(
            "本端没有音频编码器时必须回 CAPABILITY_UNSUPPORTED",
            waitUntil { errorEchoes.any { it.contains("CAPABILITY_UNSUPPORTED") } },
        )
        val failedMatches = parsedEchoes(errorEchoes)
            .filter { it["state"] == "Error" && it["error_code"] == "CAPABILITY_UNSUPPORTED" }
        assertTrue(
            "Error 的 audio_state 必须可解析；收到：$errorEchoes",
            failedMatches.isNotEmpty(),
        )
        val failed = failedMatches.first()
        assertAudioStateHasNumericKeys(failed, numericKeys)
        assertEquals("sample_rate 是 native 判别键，必须是数值", 48000L, failed["sample_rate"])
    }

    private fun assertAudioStateHasNumericKeys(root: Map<*, *>, keys: List<String>) {
        for (key in keys) {
            assertTrue(
                "audio_state 缺数值键 $key（sample_rate 是 native 判别键，缺它整条被丢）：$root",
                root.containsKey(key),
            )
        }
        assertNull("audio_state 不许带 camera_state 的 width/height：$root", root["width"])
    }

    @Test
    fun `能力位为 false 时列表 allowed 必须是 false，哪怕用户授权开着`() {
        val host = rig(allowCamera = true, allowMicrophone = true)
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)

        val lists = readMediaLists(client)
        assertEquals(
            "摄像头本批未交付（capability.camera=0），用户允许了也只能报 allowed=false",
            false,
            lists.camera,
        )
        assertEquals("音频只有 PCM、没有 AAC，allowed 同样必须是 false", false, lists.audio)
    }

    @Test
    fun `能力位为 true 时列表 allowed 跟随用户授权，不是恒 false`() {
        val host = HostRig(allowCamera = true, cameraSupported = true).also { rigs += it }
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)

        val lists = readMediaLists(client)
        assertEquals("做得到又允许了，就必须如实报 true", true, lists.camera)
        assertEquals("这一路仍然没有编码器，allowed 必须是 false", false, lists.audio)
    }

    @Test
    fun `剪贴板默认开启：宿主本端变化推通知，客户端拉取拿到文本`() {
        val clipboard = FakeClipboardBackend().apply {
            seq = 1
            text = "host-clip-1"
        }
        val host = rig(clipboardBackend = clipboard)
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        val notices = CopyOnWriteArrayList<ClipboardMsg.Notice>()
        val data = CopyOnWriteArrayList<ClipboardMsg.Data>()
        client.onClipboardNotice = { notices += it }
        client.onClipboardData = { data += it }
        client.startEchoLoop({ }, { })

        // 第一拍只建立基线；等宿主真的完成首轮 sequence() 后再改本机剪贴板。
        assertTrue(
            "宿主必须完成首轮剪贴板基线",
            clipboard.awaitSequenceCalls(1, 2_000),
        )
        clipboard.setClipboard(2, "host-clip-2")
        assertTrue(
            "宿主本端剪贴板变化必须推 clipboard 通知",
            waitUntil { notices.any { it.seq == 2L } },
        )
        val notice = notices.first { it.seq == 2L }
        assertTrue(notice.formats.contains(ClipboardMsg.Format.TEXT))

        client.sendClipboard(
            ClipboardMsg.get(ClipboardMsg.Get(seq = notice.seq, format = ClipboardMsg.Format.TEXT)),
        )
        assertTrue(
            "客户端 clipboard_get 必须拿到宿主内容",
            waitUntil { data.any { it.seq == 2L && it.isFinal } },
        )
        val got = data.first { it.seq == 2L && it.isFinal }
        assertEquals("host-clip-2", got.text)
        assertEquals("", got.errorCode)
    }

    @Test
    fun `第一条会话结束后第二条会话剪贴板仍可用`() {
        val clipboard = FakeClipboardBackend().apply {
            seq = 1
            text = "host-1"
        }
        val host = rig(clipboardBackend = clipboard)
        host.start()
        val first = connect(host)
        assertTrue(first.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })
        first.startEchoLoop({ }, { })
        assertTrue("第一条会话必须完成首轮剪贴板基线", clipboard.awaitSequenceCalls(1, 2_000))
        first.close()
        assertTrue("第一条会话必须收尾", await(host.listener.closed))

        val before = clipboard.sequenceCalls
        val second = connect(host)
        assertTrue(second.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        val notices = CopyOnWriteArrayList<ClipboardMsg.Notice>()
        val data = CopyOnWriteArrayList<ClipboardMsg.Data>()
        second.onClipboardNotice = { notices += it }
        second.onClipboardData = { data += it }
        second.startEchoLoop({ }, { })
        assertTrue(
            "第二条会话必须重新轮询剪贴板",
            clipboard.awaitSequenceCalls(before + 1, 2_000),
        )
        clipboard.setClipboard(2, "host-2")
        assertTrue(
            "第一条会话收尾不许关掉共享后端：第二条会话仍要能推通知",
            waitUntil { notices.any { it.seq == 2L } },
        )
        val notice = notices.first { it.seq == 2L }
        assertTrue("第二条会话通知必须带真实格式", notice.formats.contains(ClipboardMsg.Format.TEXT))
        second.sendClipboard(
            ClipboardMsg.get(ClipboardMsg.Get(seq = notice.seq, format = ClipboardMsg.Format.TEXT)),
        )
        assertTrue(
            "第二条会话必须还能读出剪贴板内容",
            waitUntil { data.any { it.seq == 2L && it.isFinal } },
        )
        val got = data.first { it.seq == 2L && it.isFinal }
        assertEquals("host-2", got.text)
        assertEquals("", got.errorCode)
    }

    @Test
    fun `客户端推送的剪贴板内容写进宿主本机剪贴板且不误当输入`() {
        val clipboard = FakeClipboardBackend().apply {
            seq = 1
            text = "host-old"
        }
        val host = rig(clipboardBackend = clipboard)
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })
        client.startEchoLoop({ }, { })

        client.sendClipboard(
            ClipboardMsg.notice(
                ClipboardMsg.Notice(
                    seq = 5,
                    formats = listOf(ClipboardMsg.Format.TEXT),
                    textBytes = 11,
                ),
            ),
        )
        client.sendClipboard(
            ClipboardMsg.data(
                ClipboardMsg.Data(
                    seq = 5,
                    format = ClipboardMsg.Format.TEXT,
                    offset = 0,
                    total = 11,
                    isFinal = true,
                    text = "from-client",
                ),
            ),
        )
        assertTrue(
            "宿主必须把对端 clipboard_data 写进本机剪贴板",
            waitUntil { clipboard.writes >= 1 },
        )
        assertTrue("剪贴板消息不许被误当成输入注入", host.sink.keys.isEmpty())
    }

    @Test
    fun `占位帧源接上后不崩、零帧、也不补黑帧`() {
        val host = HostRig(extraFrames = NullFrameSource()).also { rigs += it }
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(await(host.listener.connected))

        Thread.sleep(400)

        assertEquals("没有采集端就一帧都不许发，更不许补黑帧冒充有画面", 0, client.frameCount)
        assertTrue("零帧不等于会话崩了：监听与会话都还在", host.session.isRunning)
    }

    private class MediaLists(val camera: Boolean?, val audio: Boolean?)

    /** 握手后读媒体两条推送；判据只能是 cameras / devices 这两个键（线上是裸 JSON，没有 type）。 */
    private fun readMediaLists(client: SessionClient): MediaLists {
        var camera: Boolean? = null
        var audio: Boolean? = null
        val deadline = System.currentTimeMillis() + 3_000
        while (System.currentTimeMillis() < deadline && (camera == null || audio == null)) {
            val line = client.readEcho() ?: continue
            val obj = Json.parse(line) as? Map<*, *> ?: continue
            if (obj.containsKey("cameras")) camera = obj["allowed"] as? Boolean
            if (obj.containsKey("devices")) audio = obj["allowed"] as? Boolean
        }
        return MediaLists(camera, audio)
    }

    @Test
    fun `采集端报错会结束会话但保持监听，并如实上报原因`() {
        val host = rig()
        host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        host.frames.fail("屏幕录制被系统撤销")
        assertTrue("被控端必须报告会话结束", await(host.listener.closed))
        assertTrue(
            "原因必须来自采集端，而不是一句『连接已关闭』：${host.listener.closeReason}",
            host.listener.closeReason.contains("屏幕录制被系统撤销"),
        )
        assertTrue("会话结束后监听仍在（用户可以再连）", host.session.isRunning)
    }

    @Test
    fun `stop 之后端口不可达并释放按住的键`() {
        val host = rig()
        val port = host.start()
        val client = connect(host)
        assertTrue(client.srpHandshake("ABCD2345", 6_000) is SessionClient.SrpResult.Ok)
        assertTrue(waitUntil { host.frames.started })

        assertFalse("运行中端口应当可达", connectionRefused(port))
        host.session.stop()

        assertTrue("断开后端口必须不可达", waitUntil(timeoutMs = 3_000) { connectionRefused(port) })
        assertFalse(host.session.isRunning)
        assertTrue("断开必须 releaseAll", host.sink.releaseAlls >= 1)
        assertTrue("断开必须停掉帧源", host.frames.stopped >= 1)
    }

    @Test
    fun `降规格请求转给帧源`() {
        val host = rig()
        host.start()
        host.session.updateQuality(720, 15, 500)
        assertEquals(Triple(720, 15, 500), host.frames.lastQuality)
    }

    @Test
    fun `同一配对码不能重放同一个 nonce`() {
        val window = HostReplayWindow(capacity = 4)
        assertTrue(window.accept(11L))
        assertFalse("重复 nonce 必须拒", window.accept(11L))
        assertFalse("0 必须拒", window.accept(0L))
        assertTrue(window.accept(12L))
        assertTrue(window.accept(13L))
        assertTrue(window.accept(14L))
        assertTrue(window.accept(15L))
        assertEquals("窗口只保留最近 4 条", 4, window.size)
        assertTrue("最旧的已被淘汰，可以再进", window.accept(11L))
    }
}
