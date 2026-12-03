package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 会话通道传输判定的用例。
 *
 * 判据的核心是三条「不许」：
 *   1. 没有 pin 时**不许**默认明文（必须先拒绝并说明缺什么）；
 *   2. 明文只在显式开发开关下成立，且必须带常驻标识；
 *   3. 身份类失败（pin 格式不对）不许被当成「配置缺失」混过去。
 */
class SessionTransportTest {

    private val pinA = "a".repeat(64)
    private val pinB = "b".repeat(64)

    @Test
    fun configuredPinsGiveTlsWithNoBadge() {
        val decision = SessionTransport.decide(listOf(pinA, pinB), null, allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinA, pinB), decision.pins)
        assertNull(decision.badge)
        assertNull(decision.error)
        assertFalse(decision.unencrypted)
    }

    @Test
    fun typedPinOverridesConfiguredPins() {
        val decision = SessionTransport.decide(listOf(pinA), pinB, allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinB), decision.pins)
    }

    @Test
    fun typedPinIsNormalizedToLowercase() {
        val decision = SessionTransport.decide(emptyList(), pinA.uppercase(), allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinA), decision.pins)
    }

    @Test
    fun blankTypedPinFallsBackToConfiguration() {
        val decision = SessionTransport.decide(listOf(pinA), "   ", allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinA), decision.pins)
    }

    @Test
    fun malformedTypedPinIsRejectedInsteadOfIgnored() {
        // 手填错了就报错，不要「悄悄用配置里那条」——那会让用户以为自己改成功了。
        val decision = SessionTransport.decide(listOf(pinA), "not-a-pin", allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertNotNull(decision.error)
        assertTrue(decision.error!!.contains("会话 pin"))
    }

    @Test
    fun noIdentityRefusesByDefault() {
        val decision = SessionTransport.decide(emptyList(), null, allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        // 错误信息必须说清缺什么、去哪儿填 —— 用户看到的是这一句，不是日志。
        assertTrue(decision.error!!.contains("会话 pin"))
        assertTrue(decision.error!!.contains("session_pins"))
        assertNull(decision.badge)
    }

    @Test
    fun plaintextNeedsTheExplicitDevSwitchAndKeepsABadge() {
        val decision = SessionTransport.decide(emptyList(), null, allowPlaintext = true)
        assertEquals(SessionTransport.Mode.PlaintextDev, decision.mode)
        assertTrue(decision.unencrypted)
        assertEquals(SessionTransport.PLAINTEXT_BADGE, decision.badge)
        // 「未加密」三个字必须在标识里，用户扫一眼就知道这条会话是裸的。
        assertTrue(decision.badge!!.contains("未加密"))
        assertNull(decision.error)
    }

    @Test
    fun pinsWinOverThePlaintextSwitch() {
        // 调试开关存在时也要优先加密：它放行的是「没有身份时怎么连」，不是「别用身份」。
        val decision = SessionTransport.decide(listOf(pinA), null, allowPlaintext = true)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertNull(decision.badge)
    }

    @Test
    fun invalidConfiguredPinsAreDroppedNotTrusted() {
        // 配置层坏掉的一条不该让整次连接变成「带着坏值去握手」，也不该被当成合法身份。
        val decision = SessionTransport.decide(listOf("zz" + "a".repeat(62), pinB), null, false)
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinB), decision.pins)

        val allBad = SessionTransport.decide(listOf("nope"), null, allowPlaintext = false)
        assertEquals(SessionTransport.Mode.Refused, allBad.mode)
    }

    @Test
    fun duplicatePinsAreCollapsed() {
        val decision = SessionTransport.decide(listOf(pinA, pinA), null, allowPlaintext = false)
        assertEquals(listOf(pinA), decision.pins)
    }

    // —— schema_rev 15：身份随配对码下发 ——
    //
    // 这一组守的是「用户只输 6 位码」这件事能成立，同时不许它盖过更可信的来源。

    private val pinFromServer = "c".repeat(64)

    @Test
    fun lookupPinIsUsedWhenNothingElseIsConfigured() {
        // 没有任何本地身份时，服务器转述的会话 pin 就是唯一来源——这正是普通用户的路径。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            fromLookup = pinFromServer,
        )
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinFromServer), decision.pins)
    }

    @Test
    fun manifestPinsBeatLookupPin() {
        // manifest 是**签名**过的，lookup 只是服务器转述：前者更可信，不能被后者顶掉。
        val decision = SessionTransport.decide(
            configured = listOf(pinA),
            typed = null,
            allowPlaintext = false,
            fromLookup = pinFromServer,
        )
        assertEquals(listOf(pinA), decision.pins)
    }

    @Test
    fun typedPinBeatsLookupPin() {
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = pinB,
            allowPlaintext = false,
            fromLookup = pinFromServer,
        )
        assertEquals(listOf(pinB), decision.pins)
    }

    @Test
    fun lookupPinIsNormalized() {
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            fromLookup = pinFromServer.uppercase(),
        )
        assertEquals(listOf(pinFromServer), decision.pins)
    }

    @Test
    fun invalidLookupPinFallsThroughToRefusal() {
        // 服务器给了个格式不对的串：**不能**拿它去握手（会变成一次 TLS 失败），
        // 也不能因此放行明文；如实拒绝并说清缺什么。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            fromLookup = "not-a-pin",
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertTrue(decision.error!!.contains("会话证书 pin"))
    }

    @Test
    fun missingLookupPinStillRefusesAndMentionsUpgrade() {
        // 旧被控端不报 session_pin：拒绝，并且提示「升级被控端 / 手填」。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            fromLookup = "",
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertTrue(decision.error!!.contains("升级被控端"))
    }

    @Test
    fun noLocalIdentityIsDeferredWhileTheLookupIsStillPending() {
        // 连上之前的预检：会话身份只能由宿主注册时上报、lookup_reply 里回传，此刻必然还没有。
        // 判成 Refused 就等于把「用户只输 6 位码」这条正常路径永久堵死。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            lookupPending = true,
        )
        assertEquals(SessionTransport.Mode.Deferred, decision.mode)
        assertNull("Deferred 不是错误，别给用户看拒绝文案", decision.error)
        assertTrue(decision.pins.isEmpty())
        assertNull(decision.badge)
    }

    @Test
    fun aMalformedTypedPinIsStillRefusedWhileTheLookupIsPending() {
        // 用户手填了一个坏值：那是**现在**就确定的事实，不能拿「等 lookup」把它盖掉。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = "not-a-pin",
            allowPlaintext = false,
            lookupPending = true,
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertNotNull(decision.error)
    }

    @Test
    fun plaintextDevWinsOverDeferredSoTheBadgeShowsEarly() {
        // 联调构建里「明文」这句话要早点让用户看见，不能等到连接时才出现。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = true,
            lookupPending = true,
        )
        assertEquals(SessionTransport.Mode.PlaintextDev, decision.mode)
        assertNotNull(decision.badge)
    }

    // —— v1.19：空 pin + 配对码 ——
    //
    // 用户当前最高优先级那条路径：pin 留空、只输配对码。判据与 native 的
    // 「认证不能两头都空」同源：有码就放行走 TLS（身份交给 SRP），没码仍然拒绝。

    @Test
    fun emptyPinWithPairingCodeIsAllowedAsTlsAuthenticatedByTheCode() {
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = "",
            allowPlaintext = false,
            fromLookup = "",
            pairingCode = "ABCD-1234",
        )
        assertEquals(SessionTransport.Mode.TlsUnpinned, decision.mode)
        assertTrue("这一档不钉身份，pins 必须为空：${decision.pins}", decision.pins.isEmpty())
        assertEquals(SessionTransport.SRP_LABEL, decision.label)
        assertNull("TLS 会话不许带「未加密」标识", decision.badge)
        assertNull(decision.error)
    }

    @Test
    fun pinStillWinsOverPairingCode() {
        // 有 pin 就用 pin 校验：码是兜底，不该把更可信的身份降级成"配对码认过"。
        val decision = SessionTransport.decide(
            configured = listOf(pinA),
            typed = null,
            allowPlaintext = false,
            pairingCode = "ABCD-1234",
        )
        assertEquals(SessionTransport.Mode.Tls, decision.mode)
        assertEquals(listOf(pinA), decision.pins)
    }

    @Test
    fun blankPairingCodeIsNotACredential() {
        // 空白码 = 没有码。空串被当成"有认证"就是这一档最危险的错法。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            pairingCode = "   ",
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
    }

    @Test
    fun pairingCodeBeatsTheDeferredWaitingRoom() {
        // 预检时 lookup 还没发生，但码已经在手上：这次连接的身份已经确定，不必 defer。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            lookupPending = true,
            pairingCode = "ABCD-1234",
        )
        assertEquals(SessionTransport.Mode.TlsUnpinned, decision.mode)
    }

    @Test
    fun pairingCodeBeatsPlaintextDev() {
        // 联调构建也不该因为"反正允许明文"就把一条能加密的会话降级。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = true,
            pairingCode = "ABCD-1234",
        )
        assertEquals(SessionTransport.Mode.TlsUnpinned, decision.mode)
        assertNull(decision.badge)
    }

    @Test
    fun deferredDoesNotSurviveConnectTimeWithoutARealPin() {
        // 到了连接时 lookup 已回来且是空的：这时候必须拒绝，而不是继续 Deferred。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = null,
            allowPlaintext = false,
            fromLookup = "",
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertNotNull(decision.error)
    }
}
