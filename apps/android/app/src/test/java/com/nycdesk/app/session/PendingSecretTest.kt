package com.nycdesk.app.session

import com.nycdesk.app.session.state.PendingSecret
import org.junit.Assert.*
import org.junit.Test

/**
 * NYCD-474 F3：在途解锁口令的可擦持有者。
 *
 * 会话结束（断线 / 主动断开）必须能无条件清零，不能等 ack 或 35s 超时 —— 会话没了就永远
 * 不会再有对应 seq 的回包，旧的 String 字段会一直把明文留在 Activity 里。
 */
class PendingSecretTest {

    @Test
    fun holdRevealAndClearRoundTrip() {
        val secret = PendingSecret()
        assertFalse(secret.isHeld)
        assertNull(secret.reveal())

        secret.hold("hunter2!")
        assertTrue(secret.isHeld)
        assertEquals("hunter2!", secret.reveal())

        secret.clear()
        assertFalse(secret.isHeld)
        assertNull(secret.reveal())
        // 重复清零安全（会话结束与迟到的超时/ack 都可能各调一次）。
        secret.clear()
    }

    @Test
    fun emptySecretIsNotHeld() {
        val secret = PendingSecret()
        secret.hold("")
        assertFalse(secret.isHeld)
        assertNull(secret.reveal())
    }

    @Test
    fun holdingANewSecretReplacesTheOldOne() {
        val secret = PendingSecret()
        secret.hold("first")
        secret.hold("second")
        assertEquals("second", secret.reveal())
        secret.clear()
        assertNull(secret.reveal())
    }
}
