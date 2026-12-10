package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 打洞通道整段（[P2pChannel]）：STUN → 打洞 → 可靠流 → 一个能交给会话 TLS 的 [P2pSocket]。
 *
 * 这里是三段第一次**串起来**跑：假对端（[ScriptedIo]）同时扮演 STUN 服务器、打洞对端与流的
 * 对端，所以"探测拿到的映射能不能拿去打洞、打通的洞能不能承载字节"这两件必须一起成立。
 * 三段各自的判据在 [StunProbeTest]/[PunchLoopTest]/[UdpStreamTest]；这里只钉"接起来还成立"。
 *
 * 失败分级（Captain 硬要求）：每种失败都必须能一眼看出卡在哪一级 —— 用例直接断言 stage。
 */
class P2pChannelTest {

    private companion object {
        const val TICKET = 0x0BADC0DE11223344L
        val PEER = PunchAddress("203.0.113.77", 51000)
        val PEER_LOCAL = PunchAddress("192.168.1.9", 41000)
    }

    private fun offer(
        stunTargets: List<PunchAddress> = listOf(PunchAddress("stun.example", 3478)),
        peerMapping: NatMapping = NatMapping.EndpointIndependent,
        localMapping: NatMapping = NatMapping.EndpointIndependent,
        baselineRttMs: Long? = 890,
        punchTimeoutMs: Long = 3000,
        secondTarget: String? = null,
    ) = P2pChannel.Offer(
        stunTargets = stunTargets,
        signalingHost = "signal.example",
        secondTarget = secondTarget,
        peerObserved = PEER,
        peerLocal = PEER_LOCAL,
        peerSupports = true,
        peerMapping = peerMapping,
        localMapping = localMapping,
        ticket = TICKET,
        baselineRttMs = baselineRttMs,
        punchTimeoutMs = punchTimeoutMs,
    )

    /**
     * 假对端：同时扮演 STUN 服务器、打洞对端与流对端。
     *
     * 它只在**收到**相应的包之后回包 —— 这条性质让"我们真的发出了那一步"也成为被测事实。
     */
    private fun fullPeer(
        io: ScriptedIo,
        streamReply: String? = "PONG",
        secondMappedPort: Int = 62000,
        /** 对端从哪个地址回包（探测、ack、流都是同一个 socket）。 */
        peerFrom: PunchAddress = PEER,
    ) {
        // STUN 那一半交给共用夹具；这里只补打洞与流。第二个目标的映射端口不同 = 端口相关型。
        answerStun(io, mappedPort = 62000, secondMappedPort = secondMappedPort) { sent ->
            val bytes = sent.bytes
            val header = P2pWire.decodeStreamHeader(bytes)
            val punch = P2pWire.decodePunchDatagram(bytes, expectedTicket = TICKET)
            if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE) {
                replyPunch(io, sent, TICKET, peerFrom)
            } else if (header != null && bytes.size > P2pWire.STREAM_HEADER_BYTES) {
                // 流上的数据：先确认收到（累计 ack = seq+1），再把 PONG 发回去。
                io.replyAfter(10, P2pWire.encodeStreamHeader(TICKET, 0, header.seq + 1, 0),
                    peerFrom.host, peerFrom.port)
                if (streamReply != null) {
                    io.replyAfter(20, P2pWire.encodeStreamHeader(TICKET, 0, header.seq + 1, 0) +
                        streamReply.toByteArray(Charsets.US_ASCII), peerFrom.host, peerFrom.port)
                }
            }
            Unit
        }
    }

    /**
     * 打通之后这条流**真的能承载字节**（双向）：写出去的对端按流格式解出来了，
     * 对端写回来的也能从 [P2pSocket] 读出来。
     *
     * 怎么让它红过：把 `P2pChannel.attempt` 里 `UdpStream(...)` 的 ticket 换成 `TICKET + 1`
     * → 对端回的流包被判成外来包，`read()` 超时返回 0 字节，本用例红。
     */
    @Test
    fun punchesAndCarriesBytesBothWays() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        fullPeer(io)
        val outcome = P2pChannel.attempt(offer(), openIo = { io }, nowMs = { clock.now })
        assertTrue(outcome is P2pChannel.Outcome.Punched)
        val punched = outcome as P2pChannel.Outcome.Punched
        assertTrue(punched.line, punched.line.contains("path=udp_punched"))
        assertTrue("RTT 必须是量出来的：${punched.rttMs} line=${punched.line}", punched.rttMs > 0)
        // 更快自检：基线 890ms，实测 UDP 若干十毫秒 → faster=true 且带 gain。
        assertEquals(true, punched.comparison.faster)
        assertTrue(punched.comparison.line!!, punched.comparison.line!!.contains("baseline=890ms"))

        val socket = punched.socket
        socket.soTimeout = 400
        socket.getOutputStream().write("PING".toByteArray(Charsets.US_ASCII))
        socket.getOutputStream().flush()
        val buffer = ByteArray(16)
        val read = socket.getInputStream().read(buffer, 0, buffer.size)
        assertEquals("PONG", String(buffer, 0, read, Charsets.US_ASCII))
        val streamed = io.sent.mapNotNull { P2pWire.decodeStreamHeader(it.bytes) }
            .isNotEmpty()
        assertTrue("必须真的按流格式发过包", streamed)
        socket.close()
        assertTrue(socket.isClosed)
    }

    /**
     * 首包必须发往**真正打通的那个地址**，不是第一个候选（COL-243）。
     *
     * 现场（2026-12-10）：宿主日志 `p2p_path=udp_punched peer=192.168.110.217:35828`，紧接着
     * 同一条通道上的会话 TLS 10 秒一条记录都没收到。原因在这里：对端只在**本机地址**上回包
     * （srflx 那条映射是上一次蜂窝网络留下的），而旧实现把可靠流的首包目的地取成
     * `currentTargets.firstOrNull()`（= 观测地址）—— 探测是从本机地址打通的，字节却全发进死地址。
     *
     * 怎么让它红过：把 `peer = punch.punchedPeer ?: offer.peerObserved` 换回
     * `punch.currentTargets.firstOrNull() ?: offer.peerObserved`，本用例三条断言全红。
     */
    @Test
    fun streamStartsAtTheAddressThatActuallyAnswered() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        fullPeer(io, peerFrom = PEER_LOCAL)
        val outcome = P2pChannel.attempt(offer(), openIo = { io }, nowMs = { clock.now })
        assertTrue(outcome is P2pChannel.Outcome.Punched)
        val punched = outcome as P2pChannel.Outcome.Punched
        assertEquals("交出去的流必须打向回过我们的那个地址", PEER_LOCAL, punched.peer)
        // 流包（20 字节头以上）的目的地也只许是本机地址：观测地址一个字节都不许打到。
        val streamTargets = io.sent.filter { P2pWire.decodeStreamHeader(it.bytes) != null }
        assertTrue("必须真的发出过流包：${io.sent.size}", streamTargets.isNotEmpty())
        assertTrue(
            "流包不许发往观测地址 ${PEER.text()}：${streamTargets.map { it.host + ":" + it.port }}",
            streamTargets.none { it.host == PEER.host && it.port == PEER.port },
        )
        punched.socket.close()
    }

    /**
     * STUN 不通：stage=stun，且**一个打洞包都没发**（那条腿根本没开始）。
     *
     * 怎么让它红过：把 `if (!stun.ok)` 那一支删掉，会带着空映射去包对端地址，
     * stage 变成 punch、`io.sent` 里出现探测包，两条断言红。
     */
    @Test
    fun stunFailureIsGradedAndStopsBeforePunching() {
        val clock = FakeClock()
        val io = ScriptedIo(clock) // 谁都不回
        val outcome = P2pChannel.attempt(
            offer(punchTimeoutMs = 500),
            openIo = { io },
            nowMs = { clock.now },
        )
        assertTrue(outcome is P2pChannel.Outcome.Unavailable)
        val failed = outcome as P2pChannel.Outcome.Unavailable
        assertEquals(P2pChannel.Stage.Stun, failed.stage)
        assertEquals("stun_unreachable", failed.code)
        assertTrue(failed.line, failed.line.contains("stage=stun reason=stun_unreachable"))
        val punchDatagrams = io.sent.count {
            P2pWire.decodePunchDatagram(it.bytes, expectedTicket = TICKET) != null
        }
        assertEquals("STUN 都没通，不许发打洞包", 0, punchDatagrams)
    }

    /**
     * STUN 全失败**不等于不提交端点**（NYCD-166 的根因）。
     *
     * 现场（2026-12-07）：信令机只放行 TCP 8443，UDP 3478 不回包 → STUN 全失败 →
     * 旧实现在探测之后直接 return，`onProbed` 从未被调用，宿主整份日志零 `punch_offer`、
     * 零 `p2p_path=`。判据落在"交换被调用过"上，而不是"打洞成了"：后者还取决于对端。
     *
     * 怎么让它红过：把 `val exchanged = offer.onProbed?.invoke(...)` 挪回 `if (!stun.ok)` 之后，
     * `exchanged` 恒为 0，第一条断言红。
     */
    @Test
    fun stunFailureStillSubmitsEndpointBeforeGradingStun() {
        val clock = FakeClock()
        val io = ScriptedIo(clock) // STUN 与打洞都不回包
        var exchanged = 0
        var offered = 0
        val outcome = P2pChannel.attempt(
            offer(punchTimeoutMs = 200).copy(
                // STUN 之前就要把端点交出去（先发不等，让对端并行探测）。
                onLocalReady = { offered += 1 },
                onProbed = { _, _ ->
                    exchanged += 1
                    null // 对端也没报可打地址：这一级只能判死，但端点必须已经发出去过
                },
            ),
            openIo = { io },
            nowMs = { clock.now },
        )
        assertEquals("STUN 之前必须先提交一次本端端点", 1, offered)
        assertEquals("STUN 失败时也必须提交本端端点（punch_offer）", 1, exchanged)
        val failed = outcome as P2pChannel.Outcome.Unavailable
        assertEquals(P2pChannel.Stage.Stun, failed.stage)
        assertTrue(failed.line, failed.line.contains("stage=stun reason=stun_unreachable"))
    }

    /**
     * STUN 失败但对端端点可达：照样打洞，成功行必须带 `local=/remote=/rtt_ms=`（NYCD-166）。
     *
     * 跨 NAT 的成立条件是"先出手的一侧在自己的 NAT 上开洞、对端从包源学到映射再回打"，
     * 所以本端拿不到公网映射时，只要交换到了对端地址，这条腿就还有机会 —— 现在会真的跑。
     *
     * 怎么让它红过：把 `!stun.ok && ...` 提前返回改回无条件的 `if (!stun.ok) return`，
     * Punched 断言与三条字段断言全红（原文见 reports/NYCD-166.md）。
     */
    @Test
    fun stunFailureStillPunchesAndReportsBothEnds() {
        val clock = FakeClock()
        val io = ScriptedIo(clock).apply { boundPort = 41000 }
        var exchanged = 0
        // 对端只回打洞包：它自己的 STUN 成功，知道两端映射；本端 STUN 全沉默。
        io.onSend = { sent -> replyPunch(io, sent, TICKET, PEER) }
        val outcome = P2pChannel.attempt(
            offer(stunTargets = listOf(PunchAddress("119.166.153.113", 3478)), punchTimeoutMs = 500).copy(
                selfLocalHost = "192.168.1.9",
                onProbed = { _, selfLocal ->
                    exchanged += 1
                    assertEquals(PunchAddress("192.168.1.9", 41000), selfLocal)
                    PunchPeer(PEER, PEER_LOCAL, true, NatMapping.EndpointIndependent)
                },
            ),
            openIo = { io },
            nowMs = { clock.now },
        )
        assertEquals(1, exchanged)
        assertTrue(outcome is P2pChannel.Outcome.Punched)
        val punched = outcome as P2pChannel.Outcome.Punched
        assertPunchedLine(punched.line, local = "192.168.1.9:41000", remote = PEER.text())
        assertTrue(punched.line, punched.line.contains("stun=none"))
    }

    /**
     * 两端都是端口相关型：stage=punch，原因直说"打洞无解"，且不白打 3 秒。
     *
     * 怎么让它红过：把 `Offer.localMapping` 的判死前提去掉（PunchLoop 构造器那一支），
     * 就会白打到预算用尽，stage 仍是 punch 但原因变成"打洞超时"，本用例的原因断言红。
     */
    @Test
    fun symmetricToSymmetricIsGradedPunchWithItsOwnReason() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        // 两个 STUN 目标看到不同的公网端口 = 本端实测为端口相关型（对称型）。
        fullPeer(io, secondMappedPort = 62001)
        val outcome = P2pChannel.attempt(
            offer(peerMapping = NatMapping.AddressPortDependent, localMapping = NatMapping.Unknown),
            openIo = { io },
            nowMs = { clock.now },
        )
        val failed = outcome as P2pChannel.Outcome.Unavailable
        assertEquals(P2pChannel.Stage.Punch, failed.stage)
        assertTrue(failed.reason, failed.reason.contains("两端都是端口相关型 NAT"))
        assertTrue(failed.line, failed.line.contains("stage=punch reason=punch_symmetric"))
        assertTrue("判死不该耗满预算", clock.now < 3000)
    }

    /**
     * 没配置 STUN：stage=config，**连 socket 都不建**（这是配置问题，不是网络问题）。
     *
     * 怎么让它红过：把 `stunTargets.none { it.valid }` 那一支删掉，`opened` 变成 1（真去建 socket 了），本用例红。
     */
    @Test
    fun missingStunIsGradedConfigWithoutOpeningSocket() {
        var opened = 0
        val outcome = P2pChannel.attempt(
            offer(stunTargets = emptyList()),
            openIo = {
                opened += 1
                ScriptedIo(FakeClock())
            },
        )
        val failed = outcome as P2pChannel.Outcome.Unavailable
        assertEquals(P2pChannel.Stage.Config, failed.stage)
        assertEquals(0, opened)
        assertTrue(failed.line, failed.line.contains("stage=config reason=stun_not_configured"))
        assertEquals("stun_not_configured", failed.code)
    }

    /**
     * "UDP 是否更快"的判据：没有基线就**不许**声称更快（null 而不是 false）。
     *
     * 怎么让它红过：把 `baselineRttMs == null` 那一支改成返回 `faster = true`，
     * 第一条断言（null）红 —— 那正是"没人量过却宣称快了"的形状。
     */
    @Test
    fun speedVerdictDoesNotClaimWithoutABaseline() {
        val unknown = PathSpeed.verdict(37, null)
        assertNull(unknown.faster)
        assertNull(unknown.gainX)
        assertNull(unknown.line)

        val faster = PathSpeed.verdict(37, 890)
        assertEquals(true, faster.faster)
        assertTrue(faster.line!!, faster.line!!.contains("gain=24.1x"))

        val slower = PathSpeed.verdict(1200, 890)
        assertEquals(false, slower.faster)
        assertTrue(slower.line!!, slower.line!!.contains("UDP 没有更快"))
    }
}
