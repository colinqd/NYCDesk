package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import com.nycdesk.app.net.TlsPinMismatchException
import org.junit.Assert.*
import org.junit.Test
import java.net.ConnectException
import java.net.SocketTimeoutException
import javax.net.ssl.SSLHandshakeException

class AutoReconnectPolicyTest {

    private fun policy() = AutoReconnectPolicy(maxAttempts = 3, dedupMs = 2000L)

    private fun state(
        hadSession: Boolean = true,
        userClosed: Boolean = false,
        connected: Boolean = false,
        busy: Boolean = false,
    ) = AutoReconnectPolicy.State(hadSession, userClosed, connected, busy)

    private fun AutoReconnectPolicy.scheduleAt(nowMs: Long): Long? = schedule(nowMs, state())

    @Test
    fun backoffFollowsOneTwoFourAndStopsAtBudget() {
        val policy = policy()
        assertEquals(1000L, policy.scheduleAt(0))
        assertEquals(1, policy.attempts)
        assertEquals(2000L, policy.scheduleAt(2000))
        assertEquals(2, policy.attempts)
        assertEquals(4000L, policy.scheduleAt(4000))
        assertEquals(3, policy.attempts)
        assertNull("3 次预算用完必须停手", policy.scheduleAt(8000))
        assertEquals(3, policy.attempts)
    }

    @Test
    fun dedupWindowBlocksSameWaveTriggers() {
        val policy = policy()
        assertEquals(1000L, policy.scheduleAt(10_000))
        assertNull("2s 内的同一波触发不许再烧一次预算", policy.scheduleAt(11_999))
        assertEquals(1, policy.attempts)
        assertEquals(2000L, policy.scheduleAt(12_000))
        assertEquals(2, policy.attempts)
    }

    @Test
    fun resetAfterFramesAllowsFreshBackoff() {
        val policy = policy()
        policy.scheduleAt(0)
        policy.scheduleAt(2000)
        policy.reset()
        assertEquals(0, policy.attempts)
        assertEquals(1000L, policy.scheduleAt(4000))
        policy.reset()
        assertEquals("reset 也要清掉去重窗口", 1000L, policy.scheduleAt(4100))
    }

    @Test
    fun refusesWhenNoSessionUserClosedConnectedOrBusy() {
        val policy = policy()
        assertNull(policy.schedule(0, state(hadSession = false)))
        assertNull(policy.schedule(0, state(userClosed = true)))
        assertNull(policy.schedule(0, state(connected = true)))
        assertNull(policy.schedule(0, state(busy = true)))
        assertEquals(0, policy.attempts)
    }

    @Test
    fun failedAttemptBypassesDedupToContinueBackoff() {
        val policy = policy()
        assertEquals(1000L, policy.scheduleAt(0))
        // 1s 后发起、100ms 就失败：距上次排程只有 1.1s，普通触发会被 2s 去重拦住。
        assertNull(policy.scheduleAt(1100))
        assertEquals(2000L, policy.schedule(1100, state(), fromFailure = true))
        assertEquals(2, policy.attempts)
        assertEquals(4000L, policy.schedule(3200, state(), fromFailure = true))
        assertNull(policy.schedule(7300, state(), fromFailure = true))
    }

    @Test
    fun onlyTransientNetworkFailuresAreRetried() {
        assertTrue(isTransientConnectFailure(SocketTimeoutException("timeout")))
        assertTrue(isTransientConnectFailure(RuntimeException("wrap", ConnectException("refused"))))
        assertTrue(isTransientConnectFailure(SSLHandshakeException("handshake")))
        assertFalse(isTransientConnectFailure(TlsPinMismatchException(listOf("aa"), "bb")))
        assertFalse(
            isTransientConnectFailure(
                SSLHandshakeException("handshake").apply {
                    initCause(TlsPinMismatchException(listOf("aa"), "bb"))
                },
            ),
        )
        assertFalse(isTransientConnectFailure(IllegalStateException("auth")))
    }
}
