package com.nycdesk.app.net

import com.nycdesk.app.net.CandidateRouting.Local
import com.nycdesk.app.protocol.Candidate
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.ConnectException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import javax.net.ssl.SSLHandshakeException
import kotlin.math.ceil
import kotlin.math.log2

/**
 * 选路 + 首帧预算的验收（NYCD-157：同网段却走中继）。
 *
 * 现场（2026-12-05 17:06，用户真机 `.217`）：
 *   * 客户端 `candidate plan=Direct addr=192.168.110.228:7812 local=192.168.110.217/24`，
 *     探测明确说同网段可直连；
 *   * 会话却走了中继（`relay grant received addr=100.27.204.28:8443`，面板 `链路 TLSv1.3·中继`，
 *     RTT 869 ms）；
 *   * 宿主 17:06:51.32 发出的 `video_keyframe bytes=119689` 直到 17:07:03.57 才在客户端解码，
 *     `first_frame=ok waited_ms=13505`。
 *
 * 那时 `MainActivity` 的判据是「拿到中继授权就走中继」，可直连这个**已经成立的事实**被完全忽略。
 * 本文件钉三件事：可直连就先用直连（授权只作后备）、直连真的不通才回落且留事实、
 * 按现场读数算出来的首帧预算必须落在 3 秒内。
 *
 * 造红的办法：把 [SessionPath.plan] 的可直连那一支改回"有授权就走中继"
 * （= `if (grant != null) return Plan.RelayFirst(...)`），
 * `现场读数：同网段有授权时首帧必须落在 3 秒预算内` 与 `可直连 + 有授权 → 直连优先，授权只作后备`
 * 同时变红，失败原文是
 * `首帧预算 4504ms 超出 3000ms 上限：选中的路径 RTT=869ms、关键帧 119689 B（同网段候选本来 2ms 就能到）`。
 */
class SessionPathPlanTest {

    private fun candidate(addr: String, port: Int = 7812) =
        Candidate(addr = addr, port = port, proto = "tcp", kind = "host", priority = 100)

    /** 现场本机那一段：`192.168.110.217/24`。 */
    private val siteLocal = listOf(Local("192.168.110.217", 24))

    /** 移动网络（蜂窝）给的那一段：与局域网候选不同网段。 */
    private val cellular = listOf(Local("10.69.150.157", 30))

    private fun grant(
        port: Int = 8443,
        expiresAtMs: Long = NOW_MS + 60_000,
        sessionId: String = "android-1764925632000",
    ) = RelayEndpoint(
        addr = "100.27.204.28",
        port = port,
        token = "nrt1.payload.sig",
        sessionId = sessionId,
        expiresAtMs = expiresAtMs,
    )

    // ------------------------------------------------------------------
    // 选路：可直连 + 有授权 → 直连优先，授权只作后备
    // ------------------------------------------------------------------

    @Test
    fun `可直连 + 有授权 → 直连优先，授权只作后备`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), siteLocal)
        val plan = SessionPath.plan(candidatePlan, grant(), NOW_MS)
        assertTrue("现场这条必须走直连，实际是 $plan", plan is SessionPath.Plan.DirectFirst)
        plan as SessionPath.Plan.DirectFirst
        assertEquals("192.168.110.228", plan.target.addr)
        assertEquals(
            "局域网直连沿用 2s 预算（不是中继那 6s 死等）",
            CandidateRouting.LAN_DIAL_TIMEOUT_MS,
            plan.dialTimeoutMs,
        )
        assertTrue(
            "授权没有被丢掉：直连失败时它才是第二跳（日志要能看出 fallback=relay）：${plan.describe()}",
            plan.relayFallback != null && plan.describe().contains("fallback=relay"),
        )
    }

    @Test
    fun `可直连 + 没有授权 → 纯直连`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), siteLocal)
        val plan = SessionPath.plan(candidatePlan, null, NOW_MS) as SessionPath.Plan.DirectFirst
        assertNull("服务器没配中继：没有后备，直连失败就是失败", plan.relayFallback)
        assertTrue(plan.describe().contains("fallback=none"))
    }

    @Test
    fun `可直连 + 票据已过期 → 仍走直连，票据不再当后备`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), siteLocal)
        // 直连这条路成立时，一张废票不该拦住会话：它影响的是"还有没有第二跳"。
        val plan = SessionPath.plan(candidatePlan, grant(expiresAtMs = NOW_MS), NOW_MS)
        plan as SessionPath.Plan.DirectFirst
        assertNull("过期票据不能当后备（拨了也只会报 EXPIRED）", plan.relayFallback)
    }

    // ------------------------------------------------------------------
    // 不可直连：只能中继，没有中继就是明确失败
    // ------------------------------------------------------------------

    @Test
    fun `不可直连 + 有授权 → 直接中继`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), cellular)
        val plan = SessionPath.plan(candidatePlan, grant(), NOW_MS)
        plan as SessionPath.Plan.RelayFirst
        assertEquals("100.27.204.28", plan.endpoint.addr)
        assertEquals(
            "日志要写清为什么没直连：${plan.describe()}",
            SessionPath.REASON_CANDIDATE_UNREACHABLE,
            plan.reason,
        )
        assertTrue(plan.describe().contains("path=relay"))
    }

    @Test
    fun `不可直连 + 无授权 → 明确失败，并给出两条出路`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), cellular)
        val plan = SessionPath.plan(candidatePlan, null, NOW_MS)
        plan as SessionPath.Plan.Unreachable
        assertEquals(
            SessionPath.REASON_RELAY_REQUIRED_WITHOUT_GRANT,
            plan.reason,
        )
        val message = SessionPath.unreachableMessage(plan, cellular)
        assertTrue("要指出本机不在那个网段：$message", message.contains("10.69.150.157"))
        assertTrue("出路一：连同一个网络", message.contains("同一个 WiFi"))
        assertTrue("出路二：让被控端启用中继", message.contains("中继"))
        assertFalse("不许把底层异常原文丢给用户：$message", message.contains("failed to connect"))
    }

    @Test
    fun `不可直连 + 票据已过期 → 报授权过期，不悄悄换成直连`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), cellular)
        try {
            SessionPath.plan(candidatePlan, grant(expiresAtMs = NOW_MS), NOW_MS)
            throw AssertionError("过期票据在只有中继一条腿时必须报错")
        } catch (e: RelayException.GrantExpired) {
            assertEquals(RelayException.CODE_GRANT_EXPIRED, e.code)
        }
    }

    @Test
    fun `候选表为空 → 报它自己的话，不猜`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("0.0.0.0"), candidate("127.0.0.1")), siteLocal)
        val plan = SessionPath.plan(candidatePlan, grant(), NOW_MS)
        plan as SessionPath.Plan.Unreachable
        assertNull(plan.candidate)
        assertEquals(
            "候选表为空时只有计划层知道原因（这里借用探测那层的原文）",
            candidatePlan.reason,
            SessionPath.unreachableMessage(plan, siteLocal),
        )
    }

    // ------------------------------------------------------------------
    // 回落判据：只有"这条路不通"才允许换路
    // ------------------------------------------------------------------

    @Test
    fun `连接层失败才允许回落中继`() {
        assertTrue("同网段拨不通的典型形态", SessionPath.isConnectivityFailure(SocketTimeoutException("after 2000ms")))
        assertTrue("端口没开", SessionPath.isConnectivityFailure(ConnectException("Connection refused")))
        assertTrue("主机名/路由不可达", SessionPath.isConnectivityFailure(UnknownHostException("host")))
        assertTrue(
            "握手不成（对端不是我们的被控端）也算路不通",
            SessionPath.isConnectivityFailure(SSLHandshakeException("Received fatal alert")),
        )
        assertTrue(
            "被包在握手异常里的连接层原因同样算",
            SessionPath.isConnectivityFailure(
                SSLHandshakeException("handshake").apply { initCause(ConnectException("reset")) },
            ),
        )
        // COL-259：本端的硬预算到点 = 这一条腿没成。它曾经不在白名单里，于是打洞交接花光
        // 5 秒之后整次连接被抛掉了 —— 旁边那条好好的 TCP 直连一次都没被拨过。
        assertTrue(
            "打洞交接的预算到点必须能改拨另一条腿",
            SessionPath.isConnectivityFailure(LegDeadline.Expired(5_000, LegDeadline.STAGE_PUNCH_HANDOFF)),
        )
    }

    @Test
    fun `身份类失败一律不许换路再试`() {
        // 换了路它们还会以同样的方式失败，而"用中继再试一次"会把「身份变了」洗成「直连偶发不通」
        //（NYCD-34/NYCD-40 的老病）。
        val pin = TlsPinMismatchException(expected = listOf("aa".repeat(32)), actual = "bb".repeat(32))
        assertFalse(
            "JSSE 会把 CertificateException 包进 SSLHandshakeException：按最外层判就会误回落",
            SessionPath.isConnectivityFailure(SSLHandshakeException("handshake failed").apply { initCause(pin) }),
        )
        assertFalse(SessionPath.isConnectivityFailure(pin))
        assertFalse(
            SessionPath.isConnectivityFailure(
                TlsIdentityChangedException("192.168.110.228", "aa", "bb"),
            ),
        )
        assertFalse(
            SessionPath.isConnectivityFailure(
                RelayException.Rejected("bad_token", "100.27.204.28", 8443),
            ),
        )
        assertFalse(
            SessionPath.isConnectivityFailure(SessionChannel.RefusedException("没有可信身份")),
        )
        // SRP 失败在 Android 侧是裸 IOException（只有原文，没有类型）：
        // 白名单判据必须把它留在"不许回落"那一侧。
        assertFalse(SessionPath.isConnectivityFailure(java.io.IOException("SRP 握手失败：mismatch")))
    }

    @Test
    fun `裸 CertificateException 带 TLS_PIN_MISMATCH 时也不许换路`() {
        // TlsPin.pinOnlyTrustManager 抛的就是这条（裸 CertificateException，没有类型），
        // JSSE 再包一层 SSLHandshakeException —— 类型白名单认不出来，消息里认出来。
        val wrapped = SSLHandshakeException("handshake failed").apply {
            initCause(java.security.cert.CertificateException("TLS_PIN_MISMATCH: 期望 aa，实际 bb"))
        }
        assertFalse(
            "错 pin 被当成路径问题 = 用中继把「身份变了」洗成「直连偶发不通」",
            SessionPath.isConnectivityFailure(wrapped),
        )
        val chain = SSLHandshakeException("handshake failed").apply {
            initCause(java.security.cert.CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链"))
        }
        assertFalse("证书链不全同样是安全策略失败，不是路不通", SessionPath.isConnectivityFailure(chain))
    }

    @Test
    fun `回落留痕：一行事实，不带票据`() {
        val line = SessionPath.fallbackLine(
            "192.168.110.228:7812",
            "100.27.204.28:8443",
            SocketTimeoutException("connect timed out"),
        )
        assertTrue("要能一眼看出从哪条路掉到哪条路：$line", line.startsWith("path=direct→relay"))
        assertTrue(line.contains("from=192.168.110.228:7812"))
        assertTrue(line.contains("to=100.27.204.28:8443"))
        assertTrue(line.contains("SocketTimeoutException"))
        assertFalse("票据是一次性凭据，绝不进日志：$line", line.contains("nrt1.payload.sig"))
    }

    // ------------------------------------------------------------------
    // 首帧预算：一条链路要多久才出第一个像素
    // ------------------------------------------------------------------

    /**
     * 首帧预算（毫秒）。三项都取自能测到的读数，不是"感觉"：
     *   1. 一个 RTT：`session.keyframe_request` 传到对端、对端开始编码；
     *   2. 慢启动轮数 × RTT：一颗 IDR 要过线，拥塞窗从 10 个满段起按每往返翻倍
     *      （`W0 = 10 × 1460 B`），`n` 轮后能送出去的字节是 `W0 × (2^n − 1)`；
     *   3. 串行化时间：`bytes / 带宽`（现场 6 Mbps）。
     *
     * 这个模型对中继是**低估**的（现场实测 8.4 s 在途，模型算出 4.5 s），所以"模型也超 3 秒"
     * 是一个保守的结论。真机复验不在本线程范围（不碰手机）。
     */
    private fun firstFrameBudgetMs(rttMs: Long, keyframeBytes: Int, linkKbps: Long): Long {
        val window = INITIAL_WINDOW_SEGMENTS * SEGMENT_BYTES
        val rounds = ceil(log2(keyframeBytes.toDouble() / window + 1.0)).toInt()
        val serializationMs = keyframeBytes * 8L / linkKbps
        return (1 + rounds) * rttMs + serializationMs
    }

    @Test
    fun `现场读数：同网段有授权时首帧必须落在 3 秒预算内`() {
        val candidatePlan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), siteLocal)
        assertEquals(CandidateRouting.Route.Direct, candidatePlan.route)

        val plan = SessionPath.plan(candidatePlan, grant(), NOW_MS)
        val firstRttMs = when (plan) {
            is SessionPath.Plan.DirectFirst -> LAN_RTT_MS
            is SessionPath.Plan.RelayFirst -> SITE_RELAY_RTT_MS
            is SessionPath.Plan.Unreachable -> throw AssertionError("现场这条路是通的：$plan")
        }
        val budget = firstFrameBudgetMs(firstRttMs, SITE_KEYFRAME_BYTES, SITE_LINK_KBPS)
        assertTrue(
            "首帧预算 ${budget}ms 超出 ${FIRST_FRAME_TARGET_MS}ms 上限：" +
                "选中的路径 RTT=${firstRttMs}ms、关键帧 ${SITE_KEYFRAME_BYTES} B" +
                "（同网段候选本来 2ms 就能到）",
            budget <= FIRST_FRAME_TARGET_MS,
        )
    }

    @Test
    fun `中继路径本身的预算确实超过 3 秒（证明上面那条断言不是恒真）`() {
        // 反面：把同样的模型用到现场的中继读数上，必须红 —— 否则"≤3s"这条检查没在检查东西。
        val relayBudget = firstFrameBudgetMs(SITE_RELAY_RTT_MS, SITE_KEYFRAME_BYTES, SITE_LINK_KBPS)
        assertTrue(
            "中继路径预算 ${relayBudget}ms 竟然没超过 3 秒：模型或读数有一处错了，" +
                "靠它判「直连优先」就失去意义",
            relayBudget > FIRST_FRAME_TARGET_MS,
        )
    }

    private companion object {
        /** 假时钟的"现在"（票据过期判定要用）。 */
        const val NOW_MS = 1_000_000L

        /** 首帧上限：3 秒。超过它用户就把"连上了"读成"卡住了"。 */
        const val FIRST_FRAME_TARGET_MS = 3_000L

        /** 同网段直连的实测 RTT 量级（现场 2ms 级；取 2 已偏保守）。 */
        const val LAN_RTT_MS = 2L

        /** 现场中继读数：面板 `RTT 869 ms`。 */
        const val SITE_RELAY_RTT_MS = 869L

        /** 现场宿主发出的那颗关键帧：`video_keyframe frame_id=0 bytes=119689`。 */
        const val SITE_KEYFRAME_BYTES = 119_689

        /** 现场链路码率量级（中继 6 Mbps）。 */
        const val SITE_LINK_KBPS = 6_000L

        const val INITIAL_WINDOW_SEGMENTS = 10
        const val SEGMENT_BYTES = 1_460
    }
}
