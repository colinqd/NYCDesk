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
}
