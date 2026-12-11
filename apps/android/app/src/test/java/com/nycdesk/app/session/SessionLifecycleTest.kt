package com.nycdesk.app.session

import com.nycdesk.app.session.SessionLifecycle.Effect
import com.nycdesk.app.session.SessionLifecycle.Phase
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 会话生命周期状态机。
 *
 * 覆盖「切后台不掉线」这条链路上最容易写错的三个判断：前台服务什么时候起
 * （必须趁界面可见）、什么时候停（socket 死了就没有保活的意义）、以及回前台时
 * 该恢复画面还是该报断开。
 */
class SessionLifecycleTest {

    private fun started(): SessionLifecycle = SessionLifecycle().apply { beginConnect() }

    @Test
    fun startsKeepAliveWhenConnecting() {
        val lifecycle = SessionLifecycle()

        val effects = lifecycle.beginConnect()

        assertEquals(Phase.CONNECTING, lifecycle.phase)
        assertEquals(listOf(Effect.StartKeepAlive), effects)
        assertTrue(lifecycle.keepAliveWanted)
    }

    @Test
    fun doesNotStartKeepAliveTwice() {
        val lifecycle = started()

        assertEquals(emptyList<Effect>(), lifecycle.beginConnect())
    }

    @Test
    fun keepsServiceRunningAfterSessionReady() {
        val lifecycle = started()

        assertEquals(emptyList<Effect>(), lifecycle.sessionReady())
        assertEquals(Phase.LIVE, lifecycle.phase)
        assertTrue(lifecycle.keepAliveWanted)
    }

    @Test
    fun doesNotStopServiceOnBackground() {
        val lifecycle = started()
        lifecycle.sessionReady()

        val effects = lifecycle.appBackgrounded()

        assertEquals(emptyList<Effect>(), effects)
        assertFalse(lifecycle.visible)
        assertTrue(lifecycle.keepAliveWanted)
    }

    @Test
    fun resumesVideoWhenForegroundedWithLiveSession() {
        val lifecycle = started()
        lifecycle.sessionReady()
        lifecycle.appBackgrounded()

        val effects = lifecycle.appForegrounded()

        assertEquals(listOf(Effect.ResumeVideo), effects)
        assertTrue(lifecycle.visible)
    }

    @Test
    fun doesNotResumeVideoWhileStillConnecting() {
        val lifecycle = started()
        lifecycle.appBackgrounded()

        assertEquals(emptyList<Effect>(), lifecycle.appForegrounded())
    }

    @Test
    fun stopsServiceAndReportsDropWhenSocketDies() {
        val lifecycle = started()
        lifecycle.sessionReady()

        val effects = lifecycle.sessionDied("socket closed")

        assertEquals(Phase.DROPPED, lifecycle.phase)
        assertEquals(
            listOf(Effect.StopKeepAlive, Effect.SessionDropped("socket closed")),
            effects,
        )
        assertFalse(lifecycle.keepAliveWanted)
    }

    @Test
    fun stopsServiceWhenHandshakeDies() {
        val lifecycle = started()

        val effects = lifecycle.sessionDied("handshake aborted")

        assertEquals(Phase.DROPPED, lifecycle.phase)
        assertEquals(listOf(Effect.StopKeepAlive, Effect.SessionDropped("handshake aborted")), effects)
    }

    @Test
    fun ignoresDeathOfSessionThatNeverConnected() {
        val lifecycle = SessionLifecycle()

        assertEquals(emptyList<Effect>(), lifecycle.sessionDied("socket closed"))
        assertEquals(Phase.IDLE, lifecycle.phase)
    }

    @Test
    fun replaysDropReasonWhenForegroundedAfterBackgroundDeath() {
        val lifecycle = started()
        lifecycle.sessionReady()
        lifecycle.appBackgrounded()
        lifecycle.sessionDied("read loop died")

        val effects = lifecycle.appForegrounded()

        assertEquals(listOf(Effect.SessionDropped("read loop died")), effects)
        assertEquals(Phase.DROPPED, lifecycle.phase)
    }

    @Test
    fun stopsServiceWhenConnectFails() {
        val lifecycle = started()

        val effects = lifecycle.connectFailed()

        assertEquals(Phase.IDLE, lifecycle.phase)
        assertEquals(listOf(Effect.StopKeepAlive), effects)
        assertFalse(lifecycle.keepAliveWanted)
    }

    @Test
    fun stopsServiceOnUserDisconnectOnce() {
        val lifecycle = started()
        lifecycle.sessionReady()

        assertEquals(listOf(Effect.StopKeepAlive), lifecycle.userDisconnect())
        assertEquals(Phase.IDLE, lifecycle.phase)
        assertEquals(emptyList<Effect>(), lifecycle.userDisconnect())
    }

    /**
     * 握手期就被取消（返回上一页 / 划掉 App）：保活必须当场撤掉（COL-259）。
     *
     * 只测 LIVE 那条会漏掉它 —— 握手期间的取消是「连接页点了连接、又退出去」这条常见路径，
     * 服务留着就是一条「会话进行中」的假通知。
     */
    @Test
    fun stopsServiceWhenHandshakeIsCancelled() {
        val lifecycle = started()

        val effects = lifecycle.userDisconnect()

        assertEquals(Phase.IDLE, lifecycle.phase)
        assertEquals(listOf(Effect.StopKeepAlive), effects)
        assertFalse(lifecycle.keepAliveWanted)
    }

    @Test
    fun allowsReconnectAfterDrop() {
        val lifecycle = started()
        lifecycle.sessionReady()
        lifecycle.sessionDied("socket closed")

        val effects = lifecycle.beginConnect()

        assertEquals(Phase.CONNECTING, lifecycle.phase)
        assertEquals(listOf(Effect.StartKeepAlive), effects)
        assertNull(lifecycle.dropReason)
    }
}
