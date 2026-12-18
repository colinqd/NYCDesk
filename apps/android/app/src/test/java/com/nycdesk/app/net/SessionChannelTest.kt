package com.nycdesk.app.net

import com.nycdesk.app.protocol.Candidate
import java.io.BufferedReader
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test

/**
 * 会话通道的**产品路径**（`SessionChannel.open`）：空 pin + 配对码真能连。
 *
 * 为什么要这一层：NYCD-120 把下层（`SessionClient` / native `SessionTlsConfig`）改成了
 * 「空 pin + 码 → TLS，身份交给 SRP」，但用户仍然连不上——因为 Activity 那条建链代码
 * 没把码交给 `SessionClient`，空 pin 落进明文分支，被真宿主拒掉。同一条缺陷在
 * `SessionPinOptionalTest`（直接 new `SessionClient`）里看不出来：那条用例自己把码传进去了。
 *
 * 所以这里的被测对象是**产品那个入口**，不是替身：
 *   * 上面两条用真 TLS 服务端（`TlsTestServer`）跑「空 pin + 码」与「空 pin 没码」两格；
 *     把建链里的 `pairingCode` 接线去掉，第一条会落进明文分支、`negotiatedProtocol` 变成 null。
 *   * 最后两条用**真的宿主进程**（`nycdesk_host --require-code --echo-only`），把 SRP-6a
 *     也跑完。它需要一份本机构建的宿主：`NYCDESK_HOST_E2E_EXE=<nycdesk_host.exe>`，
 *     没给就 skip（与 `host_instance_e2e_test.dart` 同一条约定：没构建过的机器不该因此变红）。
 */
class SessionChannelTest {

    private val selfSignedPin: String
        get() = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)

    private fun candidate(port: Int) = Candidate(addr = "127.0.0.1", port = port, proto = "tcp", kind = "host", priority = 1)

    /** 宿主推的统计帧：`target_kbps` 是客户端本该就地消费进自适应目标的那一项。 */
    private val statsFrame = """{"fps":30,"bitrate_kbps":8000,"target_kbps":1434,"target_fps":15}"""

    @Test
    fun emptyPinWithPairingCode_entersTlsAndRunsSrp() {
        // 空 pin + 码：TLS 不钉身份，身份只剩 SRP —— 所以假宿主这里必须**真的**演一遍
        // 握手（出挑战、验 M1、回 M2）。R-12 之前这条用例让假宿主先推一帧统计就算通过，
        // 那正好把"未认证也能连上"写成了期望值。
        TlsTestServer(
            "selfsigned.pem",
            "selfsigned.key",
            afterHandshake = { socket -> SrpHostScript.serve(socket, "123456") },
        ).use { server ->
            val opened = SessionChannel.open(
                candidate = candidate(server.port),
                configuredPins = emptyList(),
                typedPin = "",
                fromLookup = null,
                pairingCode = "123456",
                allowPlaintext = false,
            )
            try {
                assertEquals("空 pin + 码必须仍然握 TLS：$opened", "TLSv1.3", opened.client.negotiatedProtocol)
                assertEquals("不钉身份也要留下对端指纹：${opened.client.verifiedPin}", selfSignedPin, opened.client.verifiedPin)
                assertEquals("这一次必须真的跑完 SRP：${opened.srp}", SessionClient.SrpResult.Ok, opened.srp)
                assertTrue("界面要写清凭什么信对端：${opened.label}", opened.label.contains("配对码认证"))
                assertFalse("没有 pin 就不许写「pin 已校验」：${opened.label}", opened.label.contains("pin 已校验"))
            } finally {
                opened.client.close()
            }
        }
    }

    /**
     * 有码却不给 challenge（R-12）：宿主在握手完成前先推一帧统计 → 断开 + 可见原因。
     *
     * 这里断言的是**产品入口**（[SessionChannel.open]）而不是 [SessionClient] 自己：
     * 用户看到的那句话、链路真的被丢掉，都发生在这一层。前者靠异常里带 `SRP_DOWNGRADE`
     * （界面按它给"确认是你自己的机器 / 升级被控端"的口径），后者靠宿主侧看到 EOF。
     */
    @Test
    fun hostTrafficBeforeChallenge_isRefusedInsteadOfUnauthenticatedSession() {
        TlsTestServer(
            "selfsigned.pem",
            "selfsigned.key",
            afterHandshake = { socket -> TlsTestServer.writeFrame(socket, statsFrame) },
        ).use { server ->
            try {
                SessionChannel.open(
                    candidate = candidate(server.port),
                    configuredPins = emptyList(),
                    typedPin = "",
                    fromLookup = null,
                    pairingCode = "123456",
                    allowPlaintext = false,
                )
                fail("有配对码时，先到的业务帧不许变成一次未认证会话")
            } catch (e: IOException) {
                val reason = e.message.orEmpty()
                assertTrue("要报成认证失败：$reason", reason.contains("AUTH_FAILED"))
                assertTrue("要带可分类的降级标记：$reason", reason.contains(SessionClient.SRP_DOWNGRADE))
            }
        }
    }

    /**
     * 没有配对码的会话本来就不做 SRP：宿主直接推统计（老行为）必须照常可用。
     *
     * R-12 收紧的是"手里有码却不给挑战"，不是"这条链路必须做配对码认证"。这条用例把边界钉在
     * 产品入口上：pin 认得身份 → 不跑 SRP → 双向照常收发（输入帧真的到得了对端）。
     */
    @Test
    fun pinnedWithoutPairingCode_oldHostTrafficStillConnects() {
        val keyAtHost = AtomicReference<String?>(null)
        val scriptDone = CountDownLatch(1)
        TlsTestServer(
            "selfsigned.pem",
            "selfsigned.key",
            afterHandshake = { socket ->
                try {
                    // 老宿主的行为：握手完成前就推统计，之后照常收发。
                    TlsTestServer.writeFrame(socket, statsFrame)
                    socket.soTimeout = 3_000
                    val frame = SrpHostScript.readText(socket.inputStream)
                    keyAtHost.set(frame?.takeIf { it.contains("\"scan_code\":30") })
                } finally {
                    scriptDone.countDown()
                }
            },
        ).use { server ->
            val opened = SessionChannel.open(
                candidate = candidate(server.port),
                configuredPins = listOf(selfSignedPin),
                typedPin = "",
                fromLookup = null,
                pairingCode = null,
                allowPlaintext = false,
            )
            try {
                assertEquals("pin 认得身份就照常握 TLS：$opened", "TLSv1.3", opened.client.negotiatedProtocol)
                assertNull("没有码就不该跑 SRP", opened.srp)
                assertTrue("界面要写清是 pin 认的身份：${opened.label}", opened.label.contains("pin 已校验"))
                // 可用性要拿"帧真的到了对端"证明：只看 open() 返回，等于把"开出来就没人读"也算通过。
                opened.client.sendKey(30, down = true)
                assertTrue("假端脚本必须跑完才有结论", scriptDone.await(5, TimeUnit.SECONDS))
                assertNotNull("输入帧必须真的走到对端", keyAtHost.get())
            } finally {
                opened.client.close()
            }
        }
    }

    @Test
    fun emptyPinWithoutPairingCode_isRefusedBeforeDialing() {
        // 端口上没有任何监听：这条用例证明的就是"根本没拨号"。
        try {
            SessionChannel.open(
                candidate = candidate(9),
                configuredPins = emptyList(),
                typedPin = "",
                fromLookup = null,
                pairingCode = null,
                allowPlaintext = false,
            )
            fail("既没 pin 也没码必须拒绝")
        } catch (e: IOException) {
            assertTrue("拒绝要说出缺什么：${e.message}", e.message?.contains("配对码") == true)
        }
    }

    // ---------------------------------------------------------------------
    // 跨进程：真宿主 + 真 SRP（`--require-code`）+ 真 TLS
    // ---------------------------------------------------------------------

    @Test
    fun realHost_requireCode_opensSessionWithCorrectCode() {
        withRealHost(CODE) { host ->
            val opened = SessionChannel.open(
                candidate = candidate(host.port),
                configuredPins = emptyList(),
                typedPin = "",
                fromLookup = null,
                pairingCode = CODE,
                allowPlaintext = false,
            )
            try {
                assertEquals("TLSv1.3", opened.client.negotiatedProtocol)
                // 两个独立来源交叉确认"对面是谁"：宿主自己打印的 spki_pin 与客户端握手观测到的。
                assertEquals(host.spkiPin, opened.client.verifiedPin)
                assertEquals("配对码必须真的走完 SRP：${opened.srp}", SessionClient.SrpResult.Ok, opened.srp)
            } finally {
                opened.client.close()
            }
        }
    }

    @Test
    fun realHost_wrongCode_failsAsAuthenticationNotAsTimeout() {
        withRealHost(CODE) { host ->
            try {
                SessionChannel.open(
                    candidate = candidate(host.port),
                    configuredPins = emptyList(),
                    typedPin = "",
                    fromLookup = null,
                    pairingCode = "ZZZZ9999",
                    allowPlaintext = false,
                )
                fail("错配对码必须连不上")
            } catch (e: IOException) {
                val reason = e.message.orEmpty()
                assertTrue("要说是配对失败，而不是笼统的连不上：$reason", reason.contains("SRP 握手失败"))
                assertFalse("错码不许被报成超时：$reason", reason.contains("SRP_TIMEOUT"))
            }
        }
    }

    /** 起一个 `--require-code --echo-only` 的真宿主，等到它打印端口与证书指纹。 */
    private fun withRealHost(code: String, body: (HostProcess) -> Unit) {
        val exe = System.getenv("NYCDESK_HOST_E2E_EXE")
        assumeTrue("需要一份本机构建的宿主：NYCDESK_HOST_E2E_EXE=<nycdesk_host.exe>", exe != null && File(exe).isFile)
        // 单实例锁是按"档位 + 实例目录"作用的：本机可能同时跑着别人的生产宿主，
        // 直接起一个 prod 宿主会被它顶掉（`lock=refused`）。测试档位 + 临时实例目录
        // 让这条用例与那台宿主互不干扰，也在收尾时把自己建的东西删干净。
        val instanceDir = Files.createTempDirectory("nycd-session-channel-test")
        // 宿主的服务端身份用**夹具那张**证书（进程内 TlsTestServer 用的同一张）：
        //   * 它是一张签名正确的自签证书，Android 的 TOFU 管理能过；
        //   * 宿主自己生成的一次性证书签名不合法（见报告 §根因 2），那是 win_media 的缺陷，
        //     不在这条用例的范围内 —— 用它会把"接线是否通"与那个缺陷搅在一起。
        val pfx = TlsTestServer.pkcs12File("selfsigned.pem", "selfsigned.key", instanceDir.toFile())
        val process = ProcessBuilder(
            exe,
            "--listen", "127.0.0.1:0",
            "--print-port",
            "--require-code", code,
            "--echo-only",
            "--profile", "test",
            "--instance-dir", instanceDir.toString(),
            "--tls-cert-pfx", pfx.absolutePath,
            "--tls-cert-password", TlsTestServer.PKCS12_PASSWORD,
        ).redirectErrorStream(true).start()
        try {
            val reader = process.inputStream.bufferedReader()
            val host = HostProcess(process, reader)
            body(host)
        } finally {
            process.destroy()
            if (!process.waitFor(5, TimeUnit.SECONDS)) {
                process.destroyForcibly()
            }
            instanceDir.toFile().deleteRecursively()
        }
    }

    private class HostProcess(val process: Process, private val reader: BufferedReader) {
        val port: Int = readUntil("port=") { it.substringAfter("port=").trim().toInt() }
        val spkiPin: String = readUntil("spki_pin=") { it.substringAfter("spki_pin=").trim() }

        private fun <T> readUntil(marker: String, map: (String) -> T): T {
            while (true) {
                val line = reader.readLine() ?: throw AssertionError("宿主提前退出（code=${process.exitValue()}），没等到 $marker")
                if (line.contains(marker)) {
                    return map(line)
                }
            }
        }
    }

    private companion object {
        const val CODE = "AB23CD45"
    }
}
