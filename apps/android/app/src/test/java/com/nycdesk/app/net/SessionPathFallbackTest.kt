package com.nycdesk.app.net

import com.nycdesk.app.net.CandidateRouting.Local
import com.nycdesk.app.protocol.Candidate
import org.junit.Assert.*
import org.junit.Test
import java.io.Closeable
import java.io.InputStream
import java.io.OutputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

/**
 * 「直连先拨、不通才回落中继」的端到端验收（NYCD-157）。
 *
 * 这里不用假 `SessionClient`：中继那一段走的是**真**前导 + **真** TLS 握手，只是把中继换成
 * 一个把字节原样转给 `TlsTestServer` 的代理。要证明的东西只有一条 —— 回落之后拿到的是一条
 * 真的建起来的会话（而不是"日志说回落了、socket 却还指着直连"）。
 *
 * 两个方向都钉：
 *   * 直连**连不上**（端口没开）→ 回落，且中继真的被拨过、前导行带对了 session_id；
 *   * 直连**pin 不符** → **不**回落（中继一次都没被拨）：换了路它还会以同样的方式失败，
 *     而"用中继再试一次"会把「这台机器的身份变了」洗成「直连偶发不通」（NYCD-34/NYCD-40）。
 */
/**
 * 「中继被拨过没有」的等待上限（只是失败护栏，不是成功判据）：成功 = 在事件发生前看到过。
 * 取 5 s 与 awaitSubmitted 同口径，给 CI 调度留足余量。
 */
private const val RELAY_DIAL_WAIT_MS = 5_000L

class SessionPathFallbackTest {

    private fun candidate(port: Int) =
        Candidate(addr = "127.0.0.1", port = port, proto = "tcp", kind = "host", priority = 100)

    /** 本机回环：候选是回环地址时，探测只在"本机也有一块回环"时才判可直连。 */
    private val loopback = listOf(Local("127.0.0.1", 8))

    /** 本机一个没人监听的 TCP 端口：直连必然 ConnectException（用例才跑得快）。 */
    private fun closedTcpPort(): Int =
        ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { it.localPort }

    /** 「候选指向一个死端口 + 中继后备」的会话计划；回落用例共用，别把同一段 setup 抄几遍。 */
    private fun planWithClosedDirect(relayPort: Int): Pair<Int, SessionPath.Plan> {
        val closed = closedTcpPort()
        val plan = SessionPath.plan(
            CandidateRouting.plan(listOf(candidate(closed)), loopback),
            grant(relayPort),
            System.currentTimeMillis(),
        )
        return closed to plan
    }

    /** 统一的 openPlanned 入参：信任参数在回落用例里逐字相同，只有 udpOffer/relayTargets 不同。 */
    private fun openOn(
        plan: SessionPath.Plan,
        udpOffer: P2pChannel.Offer? = null,
        relayTargets: List<RelayTargets.Candidate> = emptyList(),
    ) = SessionChannel.openPlanned(
        plan = plan,
        configuredPins = listOf(SELF_SIGNED_PIN),
        typedPin = "",
        fromLookup = SELF_SIGNED_PIN,
        pairingCode = null,
        allowPlaintext = false,
        udpOffer = udpOffer,
        relayTargets = relayTargets,
    )

    private fun grant(port: Int) = RelayEndpoint(
        addr = "127.0.0.1",
        port = port,
        token = "nrt1.payload.sig",
        sessionId = "android-1764925632000",
        expiresAtMs = System.currentTimeMillis() + 60_000,
    )

    @Test
    fun `直连不通 → 回落到中继，Opened 带着回落事实`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            FakeRelay(host.port).use { relay ->
                // 端口上没有任何监听：直连必然 ConnectException（不是超时，用例才跑得快）。
                val (closedPort, plan) = planWithClosedDirect(relay.port)
                assertTrue("这条必须判成「可直连、有后备」：$plan", plan is SessionPath.Plan.DirectFirst)

                val opened = openOn(plan)
                try {
                    assertEquals("回落之后这条会话是经中继的", SessionRouteKind.RELAY, opened.route)
                    assertTrue(
                        "TLS 真的握上了（中继只是搬字节）：${opened.client.negotiatedProtocol}",
                        opened.client.negotiatedProtocol == "TLSv1.3",
                    )
                    val note = opened.fallback
                    assertNotNull("回落必须留事实，界面要显示「直连失败→中继」", note)
                    assertTrue("事实里要写清哪个地址不通：$note", note!!.contains("127.0.0.1:$closedPort"))
                    assertEquals("中继被拨了一次", 1, relay.accepted.get())
                    assertEquals(
                        "前导行必须带本次会话的 role/session_id/ticket",
                        "NYCDESK-RELAY/1 viewer android-1764925632000 nrt1.payload.sig",
                        relay.preludes.first(),
                    )
                } finally {
                    opened.client.close()
                }
            }
        }
    }

    /**
     * 打洞失败 → 仍然回落中继（NYCD-166 的边界）。
     *
     * 这一批改的是"STUN 失败也要提交端点、也可能继续打洞"，所以必须同时钉住另一半：
     * 打洞这一级怎么失败都不许把中继那条路弄丢。判据落在**真的拨过中继**并建起 TLS，
     * 而不是只检查一句回落文案。
     *
     * 怎么让它红过：把 `SessionClient.openTransport()` 里的 `udpTransport() ?: openTcpTransport()`
     * 改成 `udpTransport()!!`（或让 P2pChannel 的失败抛出），本用例在 udpTransport 处中断，
     * 三条断言（中继拨号次数/TLS/route）全红。
     */
    @Test
    fun `打洞失败 → 必须回落到中继`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            FakeRelay(host.port).use { relay ->
                val (_, plan) = planWithClosedDirect(relay.port)
                // 本机一个没人监听的 UDP 端口：STUN 一定拿不到映射（与真机 3478 被拦同形）。
                val deadUdp = java.net.DatagramSocket(0, InetAddress.getByName("127.0.0.1"))
                val deadPort = deadUdp.localPort
                deadUdp.close()
                val offer = punchOffer(
                    stunTargets = listOf(PunchAddress("127.0.0.1", deadPort)),
                    punchTimeoutMs = 200,
                    stunTimeoutMs = 100,
                )
                val opened = openOn(plan, udpOffer = offer)
                try {
                    assertEquals("打洞失败之后这条会话是经中继的", SessionRouteKind.RELAY, opened.route)
                    assertEquals("中继必须被拨一次", 1, relay.accepted.get())
                    assertTrue(
                        "失败原因必须留在界面上：${opened.client.udpFallbackLine}",
                        opened.client.udpFallbackLine.orEmpty().contains("path=udp_fallback stage=stun"),
                    )
                    assertTrue(
                        "TLS 仍然握上：${opened.client.negotiatedProtocol}",
                        opened.client.negotiatedProtocol == "TLSv1.3",
                    )
                } finally {
                    opened.client.close()
                }
            }
        }
    }

    /**
     * 跨链路候选：中继**立刻**开拨，打洞**同时**提交，中继不为打洞白等（NYCD-167 → NYCD-170）。
     *
     * 现场（167）：蜂窝网 + 信令模式，被控端只公布局域网候选。被控端当时把打洞跑在唯一的
     * accept 循环上，只要收到 punch_offer 就要跑满 3 s 预算，中继票在那段时间里一次都不会
     * 被取 —— 于是 167 让跨链路**不提交** punch_offer，代价是蜂窝网下永远看不到 `path=udp`。
     *
     * 170 把被控端改成两条腿并发之后，这两件事可以同时成立。判据因此从"提交了没有"变成
     * **"提交了，但中继没有等它"**：
     *   * `punch_offer` 确实提交过（`submitted >= 1`）—— 不是"跨链路打洞被关掉了"；
     *   * 整次建链仍在 1.5 秒内（真 TLS 经 FakeRelay）—— 中继没有为打洞让路。
     *
     * 怎么让它红过：把 `SessionChannel.relayFirst` 的 attempts 里那条 Punch 腿删掉
     * （回到 167 的 `punch=skipped reason=relay-first`），`submitted` 立刻变 0，第一条断言红。
     */
    @Test
    fun `跨链路候选 → 中继立刻开拨，打洞同时提交且中继不等它`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            FakeRelay(host.port).use { relay ->
                val plan = SessionPath.Plan.RelayFirst(
                    candidate(7812),
                    grant(relay.port),
                    CandidateRouting.LAN_DIAL_TIMEOUT_MS,
                    SessionPath.REASON_CANDIDATE_UNREACHABLE,
                )
                val deadUdp = java.net.DatagramSocket(0, InetAddress.getByName("127.0.0.1"))
                val deadPort = deadUdp.localPort
                deadUdp.close()
                val submitted = AtomicInteger()
                // 「中继没有为打洞让路」的判据是**事件顺序**，不是耗时：打洞这条腿在探测时
                // （onProbed）必须看到中继**已经被拨过**。
                //
                // 为什么不能用「整次建链 < 1500ms」：那个数在 2 核 runner 上量的是 JVM/调度器有多慢
                //（PR #9 run 149752601526：1419/1421 里只有这一条红，本地全绿）。反过来，旧顺序
                //（中继排在打洞后面）里中继在打洞预算结束前一次都不会被拨 —— 这个洞见与机器速度无关：
                // 这里的等待会走满上限，然后把 relaySeenWhilePunching 记成 false，断言直接指认顺序。
                val relaySeenWhilePunching = AtomicBoolean(false)
                val offer = punchOffer(
                    stunTargets = listOf(PunchAddress("127.0.0.1", deadPort)),
                    punchTimeoutMs = 2_000,
                    stunTimeoutMs = 300,
                    onLocalReady = { submitted.incrementAndGet() },
                    // 给一个"可打"的对端：旧顺序下打洞会真的跑满预算，而不是 STUN 一失败就退。
                    onProbed = { _, _ ->
                        if (!relaySeenWhilePunching.get()) {
                            relaySeenWhilePunching.set(awaitRelayDial(relay))
                        }
                        PunchPeer(
                            PunchAddress("127.0.0.1", deadPort),
                            PunchAddress("", 0),
                            supports = true,
                            mapping = NatMapping.Unknown,
                        )
                    },
                )
                val opened = openOn(plan, udpOffer = offer)
                try {
                    assertEquals(SessionRouteKind.RELAY, opened.route)
                    assertEquals("TLSv1.3", opened.client.negotiatedProtocol)
                    assertEquals("中继必须被拨一次", 1, relay.accepted.get())
                    // 打洞那条腿在竞速里跑，"确实提交了 punch_offer"要等它真的被调度上才看得见。
                    // 条件等待（上限 5s）替掉固定的 sleep：没提交就红，红的判据不随机器快慢变化。
                    val submitWaitMs = awaitSubmitted(submitted)
                    assertTrue(
                        "跨链路必须仍然提交 punch_offer：等了 ${submitWaitMs.first}ms 计数仍是 " +
                            "${submitted.get()}，说明打洞被关掉了",
                        submitWaitMs.second >= 1,
                    )
                    val sawRelayWhilePunching = awaitTrue(relaySeenWhilePunching)
                    assertTrue(
                        "打洞那条腿在探测时中继还没被拨过：旧顺序是「打洞跑完才拨中继」，" +
                            "等满 ${RELAY_DIAL_WAIT_MS}ms 仍没看到它 —— ${opened.raced}",
                        sawRelayWhilePunching,
                    )
                    assertTrue(
                        "中继赢了就不该切到打洞：${opened.raced}",
                        opened.raced.orEmpty().contains("winner=relay"),
                    )
                } finally {
                    opened.client.close()
                }
            }
        }
    }

    /** 等打洞那条腿真的提交过 punch_offer；返回 (实际等了多久, 计数)。上限只是失败护栏。 */
    private fun awaitSubmitted(count: AtomicInteger, timeoutMs: Long = 5_000): Pair<Long, Int> {
        val startAt = System.currentTimeMillis()
        while (count.get() < 1 && System.currentTimeMillis() - startAt < timeoutMs) Thread.sleep(10)
        return (System.currentTimeMillis() - startAt) to count.get()
    }

    /** 等 [flag] 被另一条腿置位；上限只是失败护栏（成功判据是"它被置过"）。 */
    private fun awaitTrue(flag: AtomicBoolean, timeoutMs: Long = RELAY_DIAL_WAIT_MS): Boolean {
        val startAt = System.currentTimeMillis()
        while (!flag.get() && System.currentTimeMillis() - startAt < timeoutMs) Thread.sleep(5)
        return flag.get()
    }

    /**
     * 等中继一侧真的被拨过（FakeRelay 的 accept 计数）。
     *
     * 返回 true = 在 [RELAY_DIAL_WAIT_MS] 内看到了；false = 没看到（旧顺序下打洞挡在中继前面时
     * 就是这一支）。上限只是失败护栏：成功判据是「看到过」这个事件，不是"多久看到"。
     */
    private fun awaitRelayDial(relay: FakeRelay, timeoutMs: Long = RELAY_DIAL_WAIT_MS): Boolean {
        val startAt = System.currentTimeMillis()
        while (relay.accepted.get() < 1 && System.currentTimeMillis() - startAt < timeoutMs) Thread.sleep(5)
        return relay.accepted.get() >= 1
    }

    @Test
    fun `直连 pin 不符 → 不许换中继再试`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            FakeRelay(host.port).use { relay ->
                val candidatePlan = CandidateRouting.plan(listOf(candidate(host.port)), loopback)
                val plan = SessionPath.plan(candidatePlan, grant(relay.port), System.currentTimeMillis())
                val wrongPin = "11".repeat(32)
                val failure = try {
                    SessionChannel.openPlanned(
                        plan = plan,
                        configuredPins = listOf(wrongPin),
                        typedPin = wrongPin,
                        fromLookup = SELF_SIGNED_PIN,
                        pairingCode = null,
                        allowPlaintext = false,
                    )
                    throw AssertionError("错 pin 必须失败")
                } catch (e: Exception) {
                    e
                }
                // 错 pin 在 JSSE 里是 `SSLHandshakeException` 包着裸 `CertificateException`
                // （消息 `TLS_PIN_MISMATCH: …`）——按类型判会把它当成"握不上手"，也就是会回落。
                // 断言放在**用户看到什么**上：必须读到身份变了，而不是一句"连不上"。
                assertTrue(
                    "用户看到的必须是身份错误本身，不是「连不上」：$failure",
                    failure.message?.contains("TLS_PIN_MISMATCH") == true,
                )
                assertFalse(
                    "错 pin 绝不许被当成路径问题：$failure",
                    SessionPath.isConnectivityFailure(failure),
                )
                assertEquals("身份类错误一次都不许拨中继", 0, relay.accepted.get())
            }
        }
    }
    /**
     * 中继候选链（2026-12-07 现场）：广告地址不通时必须换**本次会话已验证过**的信令入口。
     *
     * 现场那条是服务端把中继广告成自己的全局 IPv6、用户 5G 上没有路由；这里用"本机一个没开的
     * 端口"复现同一种失败（ConnectException，秒失败），因为拿真 IPv6 写字面量会让用例依赖
     * 跑测机器有没有 v6 默认路由 —— 那就不是确定性的判据了。分类与字面量本身由
     * [RelayChainTest] 用注入的 opener 钉住。
     *
     * 怎么让它红过：把 [RelayTargets.chain] 的第二项删掉（只留广告地址）→ 这里拿到
     * RelayException.Unavailable，用例红。
     */
    @Test
    fun `中继广告地址不通 → 改用信令入口建立会话，并把尝试过的地址记下来`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            FakeRelay(host.port).use { relay ->
                val closedPort = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { it.localPort }
                val grant = grant(closedPort)
                val plan = SessionPath.Plan.RelayFirst(
                    candidate(closedPort),
                    grant,
                    CandidateRouting.WAN_DIAL_TIMEOUT_MS,
                    SessionPath.REASON_CANDIDATE_UNREACHABLE,
                )
                val targets = RelayTargets.chain(grant, "127.0.0.1", relay.port)
                assertEquals("广告地址 + 信令入口", 2, targets.size)
                val opened = openOn(plan, relayTargets = targets)
                try {
                    assertEquals(SessionRouteKind.RELAY, opened.route)
                    assertEquals("TLSv1.3", opened.client.negotiatedProtocol)
                    val tried = opened.client.relayTriedLine
                    assertNotNull("换过地址必须留痕（面板要显示）：$tried", tried)
                    assertTrue(
                        "要写清是哪个地址、怎么失败的：$tried",
                        tried!!.contains("127.0.0.1:$closedPort(refused)"),
                    )
                    assertEquals("信令入口那条被拨了一次", 1, relay.accepted.get())
                } finally {
                    opened.client.close()
                }
            }
        }
    }

}

/**
 * 一条会转发的假对端：把接到的字节原样交给 [upstreamPort]（真 TLS 服务端）。
 *
 * 抽成一个类而不是两处各写一份（CREW 的 dup 纪律）：中继用例与直连用例（COL-256）差的只是
 * "前面要不要先说一句前导"，转发这一段必须逐字节相同，各写一份迟早各自漂移。
 *
 * @param prelude true = 先读一行前导、回 `OK` + `PAIRED` 再转发（中继），收到的行记进 [lines]；
 *   false = 直接转发，并把**第一段字节**记进 [firstChunks]（直连：要断言客户端先说的是 TLS）。
 */
internal class ForwardingHost(
    private val upstreamPort: Int,
    private val prelude: Boolean = false,
    /**
     * 接上之后**先不说话**多少毫秒再回前导/转字节。
     *
     * 竞速用例需要「中继晚于打洞到手」这件事是**确定**的（见 [SessionPathFallbackTest] 那条
     * 跨链路用例）：不延迟的话中继在本机几毫秒就握完手，打洞那条腿还在等线程调度就已经输了、
     * 被判成 `skipped`，于是用例在量的其实是「谁先被调度」。
     */
    private val acceptDelayMs: Long = 0,
) : Closeable {

    private val server = ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"))
    private val threads = CopyOnWriteArrayList<Thread>()

    /** 被拨过几次（用来证明"拨没拨"）。 */
    val accepted = AtomicInteger()

    /** prelude 模式下依次收到的前导行。 */
    val lines = CopyOnWriteArrayList<String>()

    /** 直连模式下每条连接的第一段字节（ClientHello 或别的什么）。 */
    val firstChunks = CopyOnWriteArrayList<ByteArray>()

    val port: Int get() = server.localPort

    private val acceptLoop = Thread({
        while (true) {
            val client = try {
                server.accept()
            } catch (_: Exception) {
                return@Thread
            }
            accepted.incrementAndGet()
            Thread({ serve(client) }, "forwarding-host-conn").apply {
                isDaemon = true
                threads.add(this)
                start()
            }
        }
    }, "forwarding-host").apply { isDaemon = true; start() }

    private fun serve(client: Socket) {
        try {
            if (acceptDelayMs > 0) Thread.sleep(acceptDelayMs)
            val input = client.getInputStream()
            val pending: ByteArray? = if (prelude) greet(input, client) else firstChunk(client, input)
            if (pending == null) return
            Socket(InetAddress.getByName("127.0.0.1"), upstreamPort).use { upstream ->
                send(upstream, pending)
                forward(input, client.getOutputStream(), upstream)
            }
        } catch (_: Exception) {
            // 客户端主动关连接是正常收尾。
        } finally {
            runCatching { client.close() }
        }
    }

    /** 中继模式：读一行前导、回 `OK` + `PAIRED`；之后这条流全是纯字节，没有"第一段"要记。 */
    private fun greet(input: InputStream, client: Socket): ByteArray {
        lines.add(readLine(input))
        send(client, "OK android-1764925632000\nPAIRED\n".toByteArray())
        return ByteArray(0)
    }

    /** 把已经读进来的那段先交给上游（前导模式没有这一段）。 */
    private fun send(endpoint: Socket, pending: ByteArray) {
        if (pending.isEmpty()) return
        val out = endpoint.getOutputStream()
        out.write(pending)
        out.flush()
    }

    /** 直连模式：记下第一段字节（要断言客户端先说的是 TLS）；对端先关则返回 null。 */
    private fun firstChunk(client: Socket, input: InputStream): ByteArray? {
        // 只有这条流是客户端先说：给它一个上界，等不到就是用例自己的问题。
        client.soTimeout = 4_000
        val buffer = ByteArray(512)
        val got = input.read(buffer)
        if (got <= 0) return null
        val first = buffer.copyOf(got)
        firstChunks.add(first)
        return first
    }

    /** 双向转发：两个方向必须**同时**在跑，先等一个方向结束再起另一个会把握手卡住一整个超时。 */
    private fun forward(input: InputStream, output: OutputStream, upstream: Socket) {
        val up = pipe(input, upstream.getOutputStream())
        val down = pipe(upstream.getInputStream(), output)
        up.join(5_000)
        down.join(5_000)
    }

    private fun pipe(from: InputStream, to: OutputStream): Thread {
        val thread = Thread({
            val buffer = ByteArray(8 * 1024)
            try {
                while (true) {
                    val n = from.read(buffer)
                    if (n < 0) return@Thread
                    to.write(buffer, 0, n)
                    to.flush()
                }
            } catch (_: Exception) {
            }
        }, "forwarding-host-pipe").apply { isDaemon = true; start() }
        threads.add(thread)
        return thread
    }

    private fun readLine(input: InputStream): String {
        val text = StringBuilder()
        while (true) {
            val byte = input.read()
            if (byte < 0 || byte == '\n'.code) break
            text.append(byte.toChar())
        }
        return text.toString()
    }

    override fun close() {
        runCatching { server.close() }
        acceptLoop.join(1_000)
        threads.forEach { runCatching { it.join(500) } }
    }
}

/** 假中继：读一行前导、回 `OK` + `PAIRED`，然后把字节原样转给 [upstreamPort]（真 TLS 服务端）。 */
private class FakeRelay(upstreamPort: Int, acceptDelayMs: Long = 0) : Closeable {

    private val host = ForwardingHost(upstreamPort, prelude = true, acceptDelayMs = acceptDelayMs)

    /** 被拨过几次（用来证明"身份类错误没换路"）。 */
    val accepted: AtomicInteger get() = host.accepted

    /** 依次收到的前导行。 */
    val preludes: List<String> get() = host.lines

    val port: Int get() = host.port

    override fun close() = host.close()
}
