package com.nycdesk.app.session

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 远程解锁状态机的用例。
 *
 * 这些断言守的是三条**产品**事实，不是「字段能赋值」：
 *   1. 状态未知/未锁屏时**发不出去**（口令会打到用户正在用的桌面上）；
 *   2. 机会只有 3 次且不自动重试（Windows 账户锁定策略会把重试变成事故）；
 *   3. 每一种失败都有自己的文案（改密码 / 等锁定 / 去开服务 / 看日志）。
 */
class RemoteUnlockStateTest {

    private fun lockedState(): RemoteUnlockState =
        RemoteUnlockState().apply { onPeerLockState(true, seq = 1) }

    @Test
    fun cannotAttemptBeforeLockStateIsKnown() {
        val state = RemoteUnlockState()
        assertNull(state.peerLocked)
        assertFalse(state.canAttempt)
        assertNull(state.beginAttempt("pw"))
        assertNotNull(state.blockedReason())
    }

    @Test
    fun cannotAttemptWhenPeerIsUnlocked() {
        val state = RemoteUnlockState().apply { onPeerLockState(false, seq = 1) }
        assertFalse(state.canAttempt)
        assertNull(state.beginAttempt("pw"))
    }

    @Test
    fun emptyPasswordIsNotAnAttempt() {
        val state = lockedState()
        assertNull(state.beginAttempt(""))
        assertEquals(0, state.attemptsUsed)
        assertTrue(state.canAttempt)
    }

    @Test
    fun attemptsAreCappedAtThreeAndEachOneIsManual() {
        val state = lockedState()
        repeat(RemoteUnlockState.MAX_ATTEMPTS) { index ->
            val seq = state.beginAttempt("pw$index")
            assertNotNull(seq)
            state.noteAttemptSent(seq!!)
            // 在途期间不许再发第二帧：连点会让两次口令同时在飞，后到的那条会把状态改回去。
            assertFalse(state.canAttempt)
            state.onAck(seq, ok = false, errorCode = RemoteUnlockState.ERROR_WRONG_PASSWORD, message = "")
        }
        assertEquals(3, state.attemptsUsed)
        assertEquals(0, state.attemptsLeft)
        assertFalse(state.canAttempt)
        assertNull(state.beginAttempt("pw4"))
        // 用尽之后必须明确告诉用户「去本机解锁」，而不是留一个看起来还能点的入口。
        assertTrue(state.blockedReason()!!.contains("本机键盘"))
    }

    @Test
    fun newLockSessionResetsTheBudget() {
        val state = lockedState()
        repeat(3) {
            val seq = state.beginAttempt("pw")!!
            state.noteAttemptSent(seq)
            state.onAck(seq, false, RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        }
        assertEquals(0, state.attemptsLeft)
        // 先解锁再锁一次 = 新会话：上一次的失败不该继续占用机会。
        assertTrue(state.onPeerLockState(false, seq = 2))
        assertTrue(state.onPeerLockState(true, seq = 3))
        assertEquals(3, state.attemptsLeft)
        assertTrue(state.canAttempt)
    }

    @Test
    fun successMarksUnlockedAndClearsPending() {
        val state = lockedState()
        val seq = state.beginAttempt("pw")!!
        state.noteAttemptSent(seq)
        assertTrue(state.onAck(seq, ok = true, errorCode = "", message = ""))
        assertNull(state.pendingSeq)
        assertTrue(state.unlockedByRemote)
        assertFalse(state.lastFailed)
        // 宿主推送的「已解锁」状态由 lock_state 复原，这里只在 ok 时先乐观清一位门禁。
        assertEquals(false, state.peerLocked)
    }

    @Test
    fun lateAckIsIgnored() {
        val state = lockedState()
        val seq = state.beginAttempt("pw")!!
        state.noteAttemptSent(seq)
        state.onAck(seq, ok = false, errorCode = RemoteUnlockState.ERROR_WRONG_PASSWORD, message = "")
        // 同一个 seq 的第二条 ack（或早已过期的 seq）不许再改状态：否则「失败 1 次」会被
        // 一次迟到回包重置成别的次数，用户看到的机会数就开始乱跳。
        assertFalse(state.onAck(seq, ok = true, errorCode = "", message = ""))
        assertFalse(state.unlockedByRemote)
    }

    @Test
    fun eachFailureKindHasItsOwnGuidance() {
        val state = lockedState()
        val wrong = state.messageFor(RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        val notLocked = state.messageFor(RemoteUnlockState.ERROR_NOT_LOCKED, "")
        val unavailable = state.messageFor(RemoteUnlockState.ERROR_UNAVAILABLE, "")
        val disabled = state.messageFor(RemoteUnlockState.ERROR_DISABLED, "")
        val unsupported = state.messageFor(RemoteUnlockState.ERROR_CAPABILITY_UNSUPPORTED, "")

        // 四条文案必须互不相同：合成一句就是在教用户去重试一个永远不会成功的口令。
        assertEquals(5, setOf(wrong, notLocked, unavailable, disabled, unsupported).size)
        assertTrue(wrong.contains("本机键盘"))
        assertTrue(disabled.contains("停止"))
        assertTrue(unavailable.contains("不可用"))
    }

    @Test
    fun timeoutIsAFailureNotASuccess() {
        val state = lockedState()
        val seq = state.beginAttempt("pw")!!
        state.noteAttemptSent(seq)
        assertTrue(state.onTimeout(seq))
        assertNull(state.pendingSeq)
        assertFalse(state.unlockedByRemote)
        assertTrue(state.lastFailed)
    }

    @Test
    fun sendFailureDoesNotConsumeAnAttempt() {
        val state = lockedState()
        val seq = state.beginAttempt("pw")!!
        // 发送抛异常 = 口令根本没出去；罚它一次机会等于让链路故障背账户锁定的锅。
        assertTrue(state.onSendFailed(seq, "IOException"))
        assertEquals(0, state.attemptsUsed)
        assertTrue(state.canAttempt)
    }

    @Test
    fun serviceLabelNeverInventsTheTruth() {
        val state = RemoteUnlockState()
        // 没查过：不许写成「运行中」或「已停止」。
        assertEquals("解锁服务", state.serviceLabel())
        state.onServiceState(state.beginServiceQuery(), running = false, available = false, reason = "已停止")
        assertEquals("解锁服务：已停止", state.serviceLabel())
        val seq = state.beginServiceQuery()
        state.onServiceState(seq, running = true, available = false, reason = "无人登录")
        assertEquals("解锁服务：运行中（无交互会话）", state.serviceLabel())
        val seq2 = state.beginServiceQuery()
        state.onServiceState(seq2, running = true, available = true, reason = "")
        assertEquals("解锁服务：运行中", state.serviceLabel())
    }

    @Test
    fun staleServiceStateIsIgnored() {
        val state = RemoteUnlockState()
        val seq = state.beginServiceQuery()
        assertFalse(state.onServiceState(seq + 99, running = true, available = true, reason = ""))
        assertNull(state.serviceRunning)
        assertTrue(state.serviceBusy)
        assertTrue(state.onServiceState(seq, running = false, available = false, reason = ""))
        assertFalse(state.serviceBusy)
    }
}
