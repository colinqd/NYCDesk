package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import org.junit.Assert.*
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

    /** 锁着 + 服务真值 READY：发送路径（beginAttempt）现在要求 gate()==READY。 */
    private fun readyLockedState(): RemoteUnlockState =
        lockedState().apply {
            onServiceState(beginServiceQuery(), running = true, available = true, reason = "")
        }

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
        val state = readyLockedState()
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
        assertTrue("功能 2 之后还能在锁屏画面里输入", state.blockedReason()!!.contains("锁屏画面"))
    }

    @Test
    fun localUnlockResetsTheBudget() {
        // 2026-12-22 现场：3 次用光之后除了本机解锁没有任何合法重置路径，按钮永久灰掉。
        // 用户在被控端本机输对密码 = 上一轮结束，机会必须还回来。
        val state = readyLockedState()
        repeat(3) {
            val seq = state.beginAttempt("pw")!!
            state.noteAttemptSent(seq)
            state.onAck(seq, false, RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        }
        assertEquals(0, state.attemptsLeft)
        assertTrue(state.onPeerLockState(false, seq = 2))
        assertEquals(3, state.attemptsLeft)
        // 再锁一次仍然满额：解锁那一下已经清过了，不该被「新锁屏」重复计数。
        assertTrue(state.onPeerLockState(true, seq = 3))
        assertEquals(3, state.attemptsLeft)
    }

    @Test
    fun exhaustedBudgetComesBackAfterTheWindow() {
        val state = readyLockedState()
        repeat(3) { index ->
            val seq = state.beginAttempt("pw$index")!!
            state.noteAttemptSent(seq, nowMs = 1000L)
            state.onAck(seq, false, RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        }
        assertEquals(0, state.attemptsLeft)
        // 窗口内不动：用户连点三次之后立刻再点，仍然是 0。
        state.resetAttemptsIfStale(1000L + RemoteUnlockState.ATTEMPT_WINDOW_MS - 1)
        assertEquals(0, state.attemptsLeft)
        // 过了窗口就还回来。
        state.resetAttemptsIfStale(1000L + RemoteUnlockState.ATTEMPT_WINDOW_MS)
        assertEquals(3, state.attemptsLeft)
        assertTrue(state.canAttempt)
    }

    @Test
    fun exhaustedGateSaysSoInTheDockLabel() {
        val state = lockedState()
        state.onServiceState(state.beginServiceQuery(), running = true, available = true, reason = "")
        repeat(3) {
            val seq = state.beginAttempt("pw")!!
            state.noteAttemptSent(seq)
            state.onAck(seq, false, RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        }
        // 底栏不能只写「解锁」—— 那看起来还能点，点了没反应（2026-12-22 现场）。
        assertEquals("解锁·用尽", state.gateLabel())
        assertEquals(UnlockGate.EXHAUSTED, state.gate())
    }

    @Test
    fun newLockSessionResetsTheBudget() {
        val state = readyLockedState()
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
        val state = readyLockedState()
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
        val state = readyLockedState()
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
        assertTrue(wrong.contains("锁屏画面"))
        assertTrue(disabled.contains("停止"))
        assertTrue(unavailable.contains("不可用"))
    }

    @Test
    fun timeoutIsAFailureNotASuccess() {
        val state = readyLockedState()
        val seq = state.beginAttempt("pw")!!
        state.noteAttemptSent(seq)
        assertTrue(state.onTimeout(seq))
        assertNull(state.pendingSeq)
        assertFalse(state.unlockedByRemote)
        assertTrue(state.lastFailed)
    }

    @Test
    fun sendFailureDoesNotConsumeAnAttempt() {
        val state = readyLockedState()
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

    /**
     * 底栏「远程解锁」这一格的三态（用户 2026-12-05：详情按钮改为远程解锁按钮）。
     *
     * 三态来自服务真值（`unlock_service_state` 的 running/available，NYCD-153 的
     * `service=… available=…` 语义），不是本地记忆值 —— 所以每一条都要能被一条回执推动。
     */
    @Test
    fun gateHasTheThreeStatesTheButtonMustShow() {
        val ready = lockedState()
        ready.onServiceState(ready.beginServiceQuery(), running = true, available = true, reason = "")
        assertEquals(UnlockGate.READY, ready.gate())

        val stopped = lockedState()
        stopped.onServiceState(stopped.beginServiceQuery(), running = false, available = false, reason = "远程解锁服务已停止")
        assertEquals("服务没跑 = 第二个态", UnlockGate.SERVICE_STOPPED, stopped.gate())
        assertTrue("必须说清去哪开：${stopped.gateReason()}", stopped.gateReason().contains("解锁服务"))

        val noSession = lockedState()
        noSession.onServiceState(noSession.beginServiceQuery(), running = true, available = false, reason = "没有交互会话")
        assertEquals("服务在跑但没人登录 = 第三个态", UnlockGate.NO_INTERACTIVE_SESSION, noSession.gate())
        assertTrue("必须说清是「无人登录」而不是「服务停了」：${noSession.gateReason()}", noSession.gateReason().contains("登录"))
    }

    @Test
    fun gateStaysHonestWhenTheTruthIsNotKnownYet() {
        val locked = lockedState()
        assertEquals("还没查服务状态：不许假装可用", UnlockGate.SERVICE_UNKNOWN, locked.gate())
        val unknownLock = RemoteUnlockState()
        assertEquals("还没收到锁屏状态", UnlockGate.LOCK_UNKNOWN, unknownLock.gate())
        val unlocked = RemoteUnlockState().apply { onPeerLockState(false, seq = 1) }
        assertEquals(UnlockGate.NOT_LOCKED, unlocked.gate())
    }

    @Test
    fun gateOrderPutsTheImpossibleCasesFirst() {
        // 解锁服务停了 + 机器本来就开着：用户要看到的是「不需要解锁」（那是现在的事实），
        // 而不是一句与当下无关的服务告警。
        val state = RemoteUnlockState().apply { onPeerLockState(false, seq = 1) }
        state.onServiceState(state.beginServiceQuery(), running = false, available = false, reason = "")
        assertEquals(UnlockGate.NOT_LOCKED, state.gate())

        // 锁着 + 服务停了：这时「服务已停止」才是拦路的那个原因。
        val locked = lockedState()
        locked.onServiceState(locked.beginServiceQuery(), running = false, available = false, reason = "")
        assertEquals(UnlockGate.SERVICE_STOPPED, locked.gate())

        // 锁着 + 可用 + 次数用尽：先说次数，再说别的。
        val exhausted = lockedState()
        exhausted.onServiceState(exhausted.beginServiceQuery(), running = true, available = true, reason = "")
        repeat(RemoteUnlockState.MAX_ATTEMPTS) {
            val seq = exhausted.beginAttempt("pw")!!
            exhausted.noteAttemptSent(seq)
            exhausted.onAck(seq, ok = false, errorCode = RemoteUnlockState.ERROR_WRONG_PASSWORD, message = "")
        }
        assertEquals(UnlockGate.EXHAUSTED, exhausted.gate())
        assertTrue(exhausted.gateReason().contains("本机键盘"))
        assertTrue(exhausted.gateReason().contains("锁屏画面"))
    }

    @Test
    fun gateLabelIsShortButNeverClaimsTheWrongState() {
        assertEquals("解锁", lockedState().gateLabel())
        val stopped = lockedState()
        stopped.onServiceState(stopped.beginServiceQuery(), running = false, available = false, reason = "")
        assertEquals("解锁·停", stopped.gateLabel())
        val noSession = lockedState()
        noSession.onServiceState(noSession.beginServiceQuery(), running = true, available = false, reason = "")
        assertEquals("解锁·无人", noSession.gateLabel())
        // 可用态 + 锁着：小字要顺带报剩余次数（一次机会都没有时才是「用尽」）。
        val ready = lockedState()
        ready.onServiceState(ready.beginServiceQuery(), running = true, available = true, reason = "")
        assertEquals("解锁 3", ready.gateLabel())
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

    @Test
    fun hostRestartSeqRegressionIsAccepted() {
        // NYCD-322 现场：宿主重启把 seq 从 2 打回 1，跨会话保留的 lastLockSeq 把新实例的
        // 第一条状态丢掉 -> 画面明明锁着，按钮写「未锁屏」。
        val state = RemoteUnlockState().apply { onPeerLockState(true, seq = 7) }
        assertEquals(true, state.peerLocked)
        assertTrue("新实例的第一条状态必须被接受", state.onPeerLockState(true, seq = 1))
        assertEquals(true, state.peerLocked)
        assertTrue(state.canAttempt)
        // 同一个 seq 的重传仍要丢掉（宿主 500ms 轮询兜底会重复报同一个值）。
        assertFalse(state.onPeerLockState(false, seq = 1))
        assertEquals(true, state.peerLocked)
    }

    /**
     * NYCD-474 F2：服务状态未知或「运行中但无交互会话」时，抽屉行曾绕过底栏的 gate 包装
     * 直接进 onUnlockTapped()，canAttempt 又只看锁屏与次数 —— 于是弹框/自动发送并扣一次机会。
     * 状态机这一层同样 fail-closed：gate() 不是 READY 就不分配 seq（= 不发包、不消耗次数）。
     */
    @Test
    fun beginAttemptRefusesWhenServiceIsNotReady() {
        val unknown = lockedState()
        assertEquals(UnlockGate.SERVICE_UNKNOWN, unknown.gate())
        assertNull("服务状态未知时不许发口令", unknown.beginAttempt("pw"))
        assertEquals("不分配 seq 就不消耗机会", 0, unknown.attemptsUsed)
        assertNull(unknown.pendingSeq)

        val noSession = lockedState()
        noSession.onServiceState(
            noSession.beginServiceQuery(),
            running = true,
            available = false,
            reason = "无交互会话",
        )
        assertEquals(UnlockGate.NO_INTERACTIVE_SESSION, noSession.gate())
        assertNull("服务在跑但没人登录时不许发口令", noSession.beginAttempt("pw"))
        assertEquals(0, noSession.attemptsUsed)
        assertNull(noSession.pendingSeq)

        val stopped = lockedState()
        stopped.onServiceState(stopped.beginServiceQuery(), running = false, available = false, reason = "已停止")
        assertEquals(UnlockGate.SERVICE_STOPPED, stopped.gate())
        assertNull("服务已停止时不许发口令", stopped.beginAttempt("pw"))
        assertEquals(0, stopped.attemptsUsed)

        // 反证：真值 READY 时照常分配 seq。
        assertNotNull(readyLockedState().beginAttempt("pw"))
    }

    @Test
    fun sessionEndClearsLockStateAndAdmitsTheNextHost() {
        val state = RemoteUnlockState().apply { onPeerLockState(true, seq = 1) }
        state.onServiceState(state.beginServiceQuery(), running = true, available = true, reason = "")
        repeat(3) {
            val seq = state.beginAttempt("pw")!!
            state.noteAttemptSent(seq)
            state.onAck(seq, false, RemoteUnlockState.ERROR_WRONG_PASSWORD, "")
        }
        state.onSessionEnded()
        // 会话结束 = 上一场的锁状态、机会数、服务真值都不再成立。
        assertNull(state.peerLocked)
        assertEquals(0, state.attemptsUsed)
        assertNull(state.serviceRunning)
        assertFalse(state.serviceBusy)
        assertEquals(UnlockGate.LOCK_UNKNOWN, state.gate())
        // 下一个宿主的第一帧（seq 可能又是 1）必须被接受。
        assertTrue(state.onPeerLockState(true, seq = 1))
        assertEquals(true, state.peerLocked)
        assertEquals(3, state.attemptsLeft)
    }
}
