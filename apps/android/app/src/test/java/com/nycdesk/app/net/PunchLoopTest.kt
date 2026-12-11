package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 打洞状态机（[PunchLoop]）的判据（NYCD-158）。
 *
 * Captain 的要求：第一条判据要**对着真实映射行为** —— 锥型 ↔ 锥型必须打通；
 * 端口相关 ↔ 端口相关必须**立刻**如实报"打不通 + 原因"，不许耗满 3 秒再报超时。
 *
 * 用例里的"对端"由 [ScriptedIo.onSend] 扮演：收到 probe 就在 [PunchPeer] 的真实地址上回
 * probe + ack。真实 NAT 的过滤行为用"从哪个地址回"来体现（这正是不对称的根源）。
 */
class PunchLoopTest {

    private companion object {
        const val TICKET = 0x1122334455L
        const val PEER_OBSERVED_PORT = 51000
        const val PEER_LOCAL_PORT = 41000
        val PEER_OBSERVED = PunchAddress("203.0.113.77", PEER_OBSERVED_PORT)
        val PEER_LOCAL = PunchAddress("192.168.1.9", PEER_LOCAL_PORT)
    }

    private fun peer(
        supports: Boolean = true,
        mapping: NatMapping = NatMapping.EndpointIndependent,
        observed: PunchAddress = PEER_OBSERVED,
        local: PunchAddress = PEER_LOCAL,
    ) = PunchPeer(observed, local, supports, mapping)

    /**
     * 对端怎么回话。默认「从观测地址、每轮 probe + ack 都回、10 ms 后」——
     * 反例用例只改其中一两个旋钮，所以它们捆在一起而不是拉一长串具名参数
     * （detekt LongParameterList：超过 6 个参数就红，而这条夹具原来有 8 个）。
     */
    private data class Reply(
        val delayMs: Long = 10,
        val from: PunchAddress = PEER_OBSERVED,
        /** ack 从哪个地址回。null = 与探测同源；不同源专门用来造"映射不一致"的反例。 */
        val ackFrom: PunchAddress? = null,
        val probe: Boolean = true,
        val ack: Boolean = true,
        /** 前几轮回 ack（默认全部）：1 = 只有一条 ack，用来造"孤包"的反例。 */
        val ackRounds: Int = Int.MAX_VALUE,
    )

    /**
     * 扮演对端：收到 probe 后，从 [Reply.from] 的地址回一条自己的 probe（token 是它自己的轮次）
     * 与一条 ack（原样回带收到的 token）。
     */
    private fun peerAnswers(io: ScriptedIo, clock: FakeClock, reply: Reply = Reply()) {
        val ackFrom = reply.ackFrom ?: reply.from
        var peerRound = 0
        io.onSend = { sent ->
            val punch = P2pWire.decodePunchDatagram(sent.bytes, expectedTicket = TICKET)
            if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE) {
                peerRound += 1
                if (reply.probe) {
                    io.replyAfter(
                        reply.delayMs,
                        P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, peerRound and 0xFFFF, TICKET),
                        reply.from.host, reply.from.port,
                    )
                }
                if (reply.ack && peerRound <= reply.ackRounds) {
                    io.replyAfter(
                        reply.delayMs,
                        P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_ACK, punch.token, TICKET),
                        ackFrom.host, ackFrom.port,
                    )
                }
            }
        }
    }

    private fun loop(
        io: UdpIo,
        clock: FakeClock,
        peer: PunchPeer = peer(),
        config: PunchConfig = PunchConfig(),
    ) = PunchLoop(io, peer, TICKET, config, { clock.now })

    /**
     * 锥型 ↔ 锥型：两侧互相打得到，必须打通，并给出真实 RTT 与初始 RTO。
     *
     * 怎么让它红过：把「双向成立」的判据改成只要 `gotAck`（去掉 `gotProbe`），
     * 本用例仍然绿；改**反**过来只要 `gotProbe` 就会在第一条 ack 到达前提前判成功，
     * 断言 `state == Punched` 之后 `punchedPeer` 变成 null 而红。真正的红点是
     * [ackAloneIsNotEnough]（只回 ack 的对端不许被打通）。
     */
    @Test
    fun coneToConePunches() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock, Reply(delayMs = 40))
        val punch = loop(io, clock)
        assertEquals(PunchState.Punched, punch.run())
        assertEquals("203.0.113.77:51000", punch.reason.substringAfter("peer=").substringBefore(' '))
        // 收包切片 20ms：脚本给的 40ms 会落在 35–45 之间（时间只能按切片前进）。
        assertTrue("rtt 必须是量出来的：${punch.stats.rttMs}", punch.stats.rttMs in 35..45)
        // ~40ms RTT → 翻倍仍在地板以下 → 初始 RTO 取地板 150ms。
        assertEquals(UDP_STREAM_RTO_FLOOR_MS, punch.initialRtoMs)
        assertTrue(punch.reason.contains("probe_tx=2"))
        // 两个目标（srflx + 本机端口）各发一次，第一轮就是 2 条 probe。
        assertEquals(PunchAddress("203.0.113.77", PEER_OBSERVED_PORT), punch.currentTargets[0])
        assertEquals(PunchAddress("192.168.1.9", PEER_LOCAL_PORT), punch.currentTargets[1])
    }

    /**
     * 端口相关 ↔ 端口相关：构造时就判死，**一条包都不发、一毫秒都不耗**。
     *
     * 怎么让它红过：把构造器里 `localMapping == AddressPortDependent && peer.mapping == …`
     * 那一支删掉 → `state` 停在 Probing、`io.sent` 非空、`clock.now` 变成 3000，三条断言全红。
     */
    @Test
    fun symmetricToSymmetricIsJudgedDeadBeforeAnyPacket() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val punch = loop(
            io, clock,
            peer = peer(mapping = NatMapping.AddressPortDependent),
            config = PunchConfig(localMapping = NatMapping.AddressPortDependent),
        )
        assertEquals(PunchState.Failed, punch.currentState)
        assertEquals(PunchFailure.SymmetricToSymmetric, punch.currentFailure)
        assertTrue(punch.reason, punch.reason.contains("两端都是端口相关型 NAT"))
        assertTrue("判死时不许发包：${io.sent.size}", io.sent.isEmpty())
        assertEquals("判死时不许耗时间", 0L, clock.now)
        assertEquals(PunchState.Failed, punch.step())
    }

    /**
     * 探测来自一个地址、ack 只来自另一个地址：**不是**一次成功（COL-243）。
     *
     * 现场：打洞宣布成功之后，会话 TLS 在那条通道上一条记录都到不了 —— 因为"成功"是靠
     * 全局的 gotProbe/gotAck 拼出来的，而交给可靠流的地址是探测来源那一个，它从没回过我们。
     *
     * 怎么让它红过：把 `step()` 里的判据换回全局 `gotProbe && gotAck`（两个布尔），
     * 本用例第一轮就 Punched。
     */
    @Test
    fun probeAndAckFromDifferentAddressesIsNotSuccess() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock, Reply(from = PEER_LOCAL, ackFrom = PEER_OBSERVED))
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 600))
        assertEquals(PunchState.Failed, punch.run())
        assertEquals(PunchFailure.Timeout, punch.currentFailure)
        // 前提：它真的在打，而且两种包都真的到过（否则这条用例会被"什么都没收到"满足）。
        assertTrue(punch.stats.probesSent >= 6)
        assertTrue(punch.stats.probesReceived > 0)
        assertTrue(punch.stats.acksReceived > 0)
        assertEquals(null, punch.punchedPeer)
    }

    /**
     * 同一地址只回一条 ack 也不算：一条包不能证明映射稳定（与 native `kAcksForPunched=2` 同值）。
     *
     * 怎么让它红过：把判据里的 `acksReceived >= ACKS_FOR_PUNCHED` 改成 `> 0`，第一轮就 Punched。
     */
    @Test
    fun singleAckIsNotEnough() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock, Reply(ackRounds = 1))
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 600))
        assertEquals(PunchState.Failed, punch.run())
        assertEquals(1, punch.stats.acksReceived)
        assertEquals(PunchFailure.Timeout, punch.currentFailure)
    }

    /**
     * 只回 ack、从不 probe 的对端**不算打通**：ack 只证明一个方向通。
     *
     * 怎么让它红过：把 `if (gotProbe && gotAck)` 改成 `if (gotAck)` →
     * 本用例第一条断言变成 Punched（假成功：后面建流时对端的包根本进不来）。
     */
    @Test
    fun ackAloneIsNotEnough() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock, Reply(probe = false))
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 600))
        assertEquals(PunchState.Failed, punch.run())
        assertEquals(PunchFailure.Timeout, punch.currentFailure)
        assertEquals(0, punch.stats.probesReceived)
        assertTrue(punch.stats.acksReceived > 0)
    }

    /**
     * 对端不声明支持打洞：立刻判死，原因直说。
     *
     * 怎么让它红过：删掉构造器里 `!peer.supports` 那一支 → 状态是 Probing、发出 probe。
     */
    @Test
    fun unsupportedPeerFailsFast() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val punch = loop(io, clock, peer = peer(supports = false))
        assertEquals(PunchFailure.PeerUnsupported, punch.currentFailure)
        assertTrue(io.sent.isEmpty())
    }

    /**
     * 对端没有任何地址（既没 srflx 也没本机端口）：判死，且原因指向"对端没 STUN 结果"。
     *
     * 怎么让它红过：删掉 `targets.isEmpty()` 那一支 → 状态停在 Probing，3 秒后报超时（错误的原因）。
     */
    @Test
    fun peerWithoutAddressFailsFast() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val empty = PunchAddress("", 0)
        val punch = loop(io, clock, peer = peer(observed = empty, local = empty))
        assertEquals(PunchFailure.NoPeerAddress, punch.currentFailure)
        assertTrue(punch.reason, punch.reason.contains("没有可用地址"))
        assertTrue(io.sent.isEmpty())
    }

    /**
     * 超时要带上可复现的数字（轮数、目标数、收到几条），不能只说"连接超时"。
     *
     * 怎么让它红过：把 `reason` 换成固定串"打洞超时"，本用例的数字断言全红。
     */
    @Test
    fun timeoutCarriesDiagnostics() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 3000, probeIntervalMs = 150))
        assertEquals(PunchState.Failed, punch.run())
        assertEquals(PunchFailure.Timeout, punch.currentFailure)
        assertTrue(punch.reason, punch.reason.contains("打洞超时 3000ms"))
        assertTrue(punch.reason, punch.reason.contains("目标 2 个"))
        assertTrue("3 秒 / 150ms 应接近 20 轮：${punch.stats.rounds}", punch.stats.rounds >= 18)
        assertEquals(0, punch.stats.probesReceived)
        assertEquals(2 * punch.stats.rounds, punch.stats.probesSent)
    }

    /**
     * peer-reflexive：对端从**我们没打过的地址**回来（它自己是端口相关型 NAT），
     * 必须把它加进目标并在上面回 ack —— 否则"我们收到了探测却永远回不去"。
     *
     * 怎么让它红过：把 `handle()` 里加地址那一支删掉 → `peerReflexiveTargets` 变 0、
     * `currentTargets` 里没有该地址、也发不出 ack（`acksSent` 仍会加，但 `io.sent` 里
     * 没有打到 203.0.113.99 的包），三条断言红。
     */
    @Test
    fun peerReflexiveAddressIsLearnedAndAcked() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        val symmetricPeer = PunchAddress("203.0.113.99", 60222)
        peerAnswers(io, clock, Reply(delayMs = 20, from = symmetricPeer))
        val punch = loop(io, clock)
        assertEquals(PunchState.Punched, punch.run())
        assertEquals(1, punch.stats.peerReflexiveTargets)
        assertTrue(punch.currentTargets.contains(symmetricPeer))
        val ackedLearned = io.sent.any {
            it.host == symmetricPeer.host && it.port == symmetricPeer.port &&
                P2pWire.decodePunchDatagram(it.bytes, expectedTicket = TICKET)?.kind == P2pWire.PUNCH_KIND_ACK
        }
        assertTrue("学到了地址就必须在它上面回 ack", ackedLearned)
    }

    /**
     * 学到的地址受 `maxTargets` 限制：不然一个扫描器能让我们把发包扇出到任意多个地址。
     *
     * 怎么让它红过：把 `targets.size < config.maxTargets` 那个条件删掉 →
     * `currentTargets.size` 变成 2 + 6 = 8，本用例红。
     */
    @Test
    fun learnedTargetsAreCapped() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        io.onSend = { sent ->
            val punch = P2pWire.decodePunchDatagram(sent.bytes, expectedTicket = TICKET)
            if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE) {
                for (index in 0 until 6) {
                    io.replyAfter(
                        5,
                        P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, index + 1, TICKET),
                        "198.51.100.${10 + index}", 40000 + index,
                    )
                }
            }
        }
        val punch = loop(io, clock, config = PunchConfig(maxTargets = 4))
        punch.run()
        assertEquals(4, punch.currentTargets.size)
        assertEquals(2, punch.stats.peerReflexiveTargets)
    }

    /**
     * 票不对的数据报一律丢弃：端口上会有扫描器、上一场打洞的残留、别的会话的探测。
     *
     * 怎么让它红过：把 `decodePunchDatagram(..., expectedTicket = ticket)` 的 expectedTicket
     * 传 null → 那张假票的 probe 会被当成对端的、`datagramsDropped` 停在 0，两条断言红。
     */
    @Test
    fun foreignTicketIsDropped() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        var injected = false
        io.onSend = { sent ->
            val punch = P2pWire.decodePunchDatagram(sent.bytes, expectedTicket = TICKET)
            if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE && !injected) {
                injected = true
                io.replyAfter(5, P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, 1, TICKET + 1))
            }
        }
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 400))
        assertEquals(PunchState.Failed, punch.run())
        assertTrue("必须记入 dropped：${punch.stats.datagramsDropped}", punch.stats.datagramsDropped > 0)
        assertEquals(0, punch.stats.probesReceived)
    }

    /**
     * ack 必须来自我们打得着的地址：打向空闲端口换回来的 ICMP/杂包不许算成功。
     *
     * 对端**确实**从目标地址发来了 probe（所以"一个方向通了"成立），但唯一的 ack 来自一个
     * 我们没打过的地址 —— 这种组合必须判失败。
     *
     * 怎么让它红过：把 `if (from in targets) gotAck = true` 的收件人条件删掉 → 本用例
     * 变成 `AssertionError: expected:<Failed> but was:<Punched>`（一个扫描器的包就能骗到"打洞成功"）。
     */
    @Test
    fun ackFromUnknownAddressDoesNotCount() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        io.onSend = { sent ->
            val punch = P2pWire.decodePunchDatagram(sent.bytes, expectedTicket = TICKET)
            if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE) {
                io.replyAfter(5, P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, 1, TICKET),
                    PEER_OBSERVED.host, PEER_OBSERVED.port)
                io.replyAfter(5, P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_ACK, punch.token, TICKET),
                    "198.51.100.250", 9999)
            }
        }
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 400))
        assertEquals(PunchState.Failed, punch.run())
        assertTrue(punch.stats.acksReceived > 0)
        assertNotEquals(PunchState.Punched, punch.currentState)
    }

    /**
     * 同一个 NAT 后面的两台机器：observed 打不通，**只有对端自报的本机地址那条路能通**。
     *
     * 为什么这条必须单独钉住：家宽里常见的形状是"两台机器在同一个 NAT 后面"，它们的 observed
     * 是同一个公网 IP 的不同端口，互相打过去会绕回 NAT 再被丢弃；只有 local 候选能通。
     * schema_rev 25 之前线上没有 local_addr，这一支在 Android 上根本写不出来。
     *
     * 怎么让它红过：把 `PunchLoop` 构造器里的 `if (peer.local.valid && ...) targets += peer.local`
     * 删掉 → 只打 observed、永远没人回 → `expected:<Punched> but was:<Failed>`。
     */
    @Test
    fun localCandidateCarriesThePunchWhenObservedIsFiltered() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        // 只从"本机地址"那条路回包；observed 方向一个包都不回来（NAT 回环被丢）。
        peerAnswers(io, clock, Reply(from = PEER_LOCAL))
        val punch = loop(io, clock, config = PunchConfig(timeoutMs = 600))
        assertEquals(PunchState.Punched, punch.run())
        assertTrue(punch.currentTargets.contains(PEER_LOCAL))
        assertEquals("打中的是本机那条路", PEER_LOCAL.text(), punch.reason.substringAfter("peer=").substringBefore(' '))
    }

    /**
     * 对端没上报本机地址（rev 24 的老对端）：只打 observed，行为与以前一致。
     *
     * 怎么让它红过：把 `peer.local.valid` 的判据改成只看端口（不看地址是否为空），
     * 目标集里会多出一个 `""` 地址，`currentTargets.size` 从 1 变 2，本用例红。
     */
    @Test
    fun absentLocalAddressFallsBackToObservedOnly() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock)
        val punch = loop(io, clock, peer = peer(local = PunchAddress("", 0)))
        assertEquals(PunchState.Punched, punch.run())
        assertEquals(1, punch.currentTargets.size)
        assertEquals(PEER_OBSERVED.text(), punch.currentTargets.first().text())
    }

    /**
     * 初始 RTO 由实测 RTT 推（裁决 1）：40ms → 地板 150；100ms → 200；2s 以上 → 天花板 2000。
     *
     * 怎么让它红过：把 [deriveInitialRtoMs] 的地板与天花板对调 → 第二次断言变 2000、第三次变 150。
     */
    @Test
    fun initialRtoFollowsMeasuredRtt() {
        assertEquals(UDP_STREAM_RTO_FLOOR_MS, deriveInitialRtoMs(0))
        assertEquals(UDP_STREAM_RTO_FLOOR_MS, deriveInitialRtoMs(40))
        assertEquals(200, deriveInitialRtoMs(100))
        assertEquals(UDP_STREAM_RTO_CAP_MS, deriveInitialRtoMs(1500))

        val clock = FakeClock()
        val io = ScriptedIo(clock)
        peerAnswers(io, clock, Reply(delayMs = 100))
        val punch = loop(io, clock)
        assertEquals(PunchState.Punched, punch.run())
        assertTrue("rtt 必须是量出来的：${punch.stats.rttMs}", punch.stats.rttMs in 90..110)
        assertEquals(deriveInitialRtoMs(punch.stats.rttMs), punch.initialRtoMs)
        assertTrue("100ms 级 RTT 的初始 RTO 应约为 2×RTT：${punch.initialRtoMs}", punch.initialRtoMs in 180..220)
    }
}
