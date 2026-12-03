package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * 会话通道的身份口径（2026-12-03 方案 §P1）：**会话 pin 可选，SRP 是另一头**。
 *
 * 为什么这条用例必须走真 TLS：要证的是「空 pin 时握手**仍然加密**、而且我们照样拿得到
 * 对端指纹」——假 TrustManager 能证明判定函数，证明不了 JSSE 把 TLS 1.3 握手跑完之后
 * `verifiedPin` 里还剩什么。桌面端的历史形态正好相反：空 pin 被当成"明文"或"直接拒绝"，
 * 两端都看不出对方是谁（NYCD-118）。
 *
 * 判据与 native `SessionTlsConfig`/`tls_provider` 一一对应：
 *   - 空 pin + 有码 → TLS 建立，身份由 SRP 承担；
 *   - 空 pin + 无码 → 认证不能两头都空（本层退到明文仅限单测/联调，生产在 gate 处拒绝）；
 *   - pin 正确 → 通过；pin 错误 → TLS_PIN_MISMATCH（不许被洗成"连不上"）。
 */
class SessionPinOptionalTest {

    private val selfSignedPin: String
        get() = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)

    private fun pinMismatchInChain(e: Throwable): Boolean {
        var current: Throwable? = e
        while (current != null) {
            if (current.message?.contains("TLS_PIN_MISMATCH") == true) return true
            current = current.cause
        }
        return false
    }

    @Test
    fun emptyPinWithCode_stillSpeaksTlsAndRecordsPeerIdentity() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val client = SessionClient(
                "127.0.0.1",
                server.port,
                timeoutMs = 3_000,
                pinHex = "",
                pairingCode = "123456",
            )
            try {
                client.connect()
                assertEquals("空 pin 时仍然必须是 TLS 1.3", "TLSv1.3", client.negotiatedProtocol)
                assertEquals(
                    "不钉身份也要拿到对端指纹：「对方是谁」不因 pin 留空而丢失",
                    selfSignedPin,
                    client.verifiedPin,
                )
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun emptyPinWithoutCode_isRefusedBeforeDialing() {
        // 产品路径的 gate（SessionTransport 与 SessionClient 同包）：没 pin 没码 = 拒绝，
        // 且要说清楚缺什么。直接把这条钉住，免得"pin 可选"被读成"可以什么都不给"。
        val decision = SessionTransport.decide(
            configured = emptyList(),
            typed = "",
            allowPlaintext = false,
        )
        assertEquals(SessionTransport.Mode.Refused, decision.mode)
        assertTrue(
            "拒绝时要说清缺什么：${decision.error}",
            decision.error?.contains("会话 pin") == true,
        )
        assertEquals("拒绝时不许显示成已加密", null, decision.badge)
    }

    @Test
    fun correctPin_passesAndMatchesThePeerIdentity() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val client = SessionClient(
                "127.0.0.1",
                server.port,
                timeoutMs = 3_000,
                pinHex = selfSignedPin,
            )
            try {
                client.connect()
                assertEquals(selfSignedPin, client.verifiedPin)
                assertEquals("TLSv1.3", client.negotiatedProtocol)
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun wrongPin_isRejectedAsPinMismatch() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val client = SessionClient(
                "127.0.0.1",
                server.port,
                timeoutMs = 3_000,
                pinHex = "0".repeat(64),
            )
            try {
                client.connect()
                fail("错 pin 必须握不上")
            } catch (e: Exception) {
                assertTrue("错 pin 要报 TLS_PIN_MISMATCH 而不是笼统的失败：$e", pinMismatchInChain(e))
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun hintCopy_isTheSharedSentence() {
        // 三端同一条文案（native/桌面/Android 各钉一份字面量）。改一处就必须三处一起改，
        // 否则用户会看到「一端说必填、另一端说可选」。
        assertEquals("会话 pin（可选）：填了就严格校验，留空则由配对码认证", SESSION_PIN_HINT)
    }
}
