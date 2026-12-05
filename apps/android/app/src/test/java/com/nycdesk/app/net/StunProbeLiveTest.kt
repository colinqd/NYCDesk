package com.nycdesk.app.net

import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File
import java.net.DatagramSocket

/**
 * 对着**真** STUN 服务器跑一次映射探测（NYCD-158）。
 *
 * 默认跳过：单测不该依赖外网（门禁机器可能没有出口，外网抖动也不该把构建判红）。
 * 需要真数据时手工开：
 * ```
 * NYCDESK_STUN_LIVE=100.27.204.28:3478 ./gradlew :app:testDebugUnitTest --tests '*StunProbeLiveTest*'
 * ```
 * 它跑完会把一行 `LIVE_STUN …` 写进 `build/stun-live.txt`：那一行就是"真机上第一个打洞参数
 * 从哪来"的证据，报告里引用的映射地址与 RTT 都从它抄。
 *
 * 为什么值得留这条用例而不是用完就删：用户会自己搭国内服务端（更近的 STUN/中继），
 * 换节点时只要改这个环境变量就能验证"配置换了、代码没改"。
 */
class StunProbeLiveTest {

    @Test
    fun probesRealStunServer() {
        val target = System.getenv("NYCDESK_STUN_LIVE").orEmpty().trim()
        assumeTrue("需要真 STUN 目标：NYCDESK_STUN_LIVE=<host:port>", target.contains(':'))
        val host = target.substringBeforeLast(':')
        val port = target.substringAfterLast(':').toInt()
        // 自建 STUN 只开一个端口时（实测 100.27.204.28 的 3479 无回包），用另一个 IP 的第二目标
        // 才能判映射行为：对称型会在两个目标上给出不同的公网端口。
        val second = System.getenv("NYCDESK_STUN_LIVE_SECOND").orEmpty().trim().takeIf { it.contains(':') }

        DatagramSocket().use { socket ->
            // 端口 0 = 让系统分配：探测用的 socket 必须就是打洞要用的那一张（映射按 socket 算）。
            socket.soTimeout = StunProbe.DEFAULT_TIMEOUT_MS
            val result = StunProbe.probe(StunProbe.SocketTransport(socket), host, port, secondTarget = second)
            val line = "LIVE_STUN target=$target local=${socket.localAddress.hostAddress}:${socket.localPort}" +
                " ok=${result.ok} mapping=${result.mapping} rtt_ms=${result.rttMs}" +
                " second=${result.secondTarget} detail=${result.detail}"
            File("build/stun-live.txt").apply { parentFile?.mkdirs() }.writeText(line + "\n")
            println(line)
            assertTrue(result.detail, result.ok)
            assertNotNull(result.mapped)
            // 回来的映射必须是能拨的地址：0.0.0.0 意味着"解析出了个空值还当成功"。
            assertTrue(result.detail, result.mapped!!.host != "0.0.0.0")
            assertTrue(result.detail, result.mapped!!.port > 0)
            assertTrue("RTT 必须是量出来的：${result.rttMs}", result.rttMs >= 0)
        }
    }
}
