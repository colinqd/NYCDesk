package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import org.junit.Assert.*
import org.junit.Test

/**
 * 锁屏 / 隐私屏的界面状态机。
 *
 * 这一套用例盯的是三类会**骗过验收**的错：
 *   1. 锁屏没有二次确认（误触代价是「这台机器在你回来之前一直是锁的」）；
 *   2. 隐私屏降级被当成成功（远端也黑，用户以为被控端在正常运行）；
 *   3. ack 的序号对错了请求（迟到的旧 ack 把新状态覆盖掉，界面开始撒谎）。
 */
class RemoteControlStateTest {

    @Test
    fun lock_needsSecondConfirmationBeforeSending() {
        val state = RemoteControlState()

        assertEquals(RemoteControlState.LockTap.NeedsConfirm, state.lockTap())
        // 只点一次不许产生任何请求：确认之前 pending 必须还是空。
        assertNull(state.pendingLockSeq)
        assertTrue(state.snapshot().banner == null)

        val seq = state.confirmLock()
        assertNotNull(seq)
        assertEquals(seq, state.pendingLockSeq)

        // 同一次点击里连点两下（对话框弹了两次）也只发出一次请求。
        assertNull(state.confirmLock())
    }

    @Test
    fun lock_ackOk_keepsBannerSayingUnlockIsLocal() {
        val state = RemoteControlState()
        val seq = state.confirmLock()!!

        state.onLockAck(seq, ok = true, errorCode = "", message = "", lockError = 0)

        assertTrue(state.lockRequested)
        assertNull(state.pendingLockSeq)
        val snapshot = state.snapshot()
        assertTrue(snapshot.lockRequested)
        assertFalse(snapshot.lockBusy)
        // 关键：提示条必须同时说清「已请求」与「要在本机解锁」——
        // 只说「已锁屏」会让用户以为可以在 App 里解锁。
        val banner = snapshot.banner ?: error("锁屏成功后必须有提示条")
        assertTrue(banner.contains("已请求远端锁屏"))
        // 功能 2 之后不再是「画面变黑、只能去本机解锁」：锁屏画面可看可输入。
        assertTrue(banner.contains("锁屏桌面"))
        assertTrue(banner.contains("直接"))
        assertEquals(RemoteControlState.BannerKind.Warning, snapshot.bannerKind)
        // 已经锁了：按钮再点也不该再弹确认、再发请求。
        assertEquals(RemoteControlState.LockTap.Ignored, state.lockTap())
    }

    @Test
    fun lock_ackFailureUsesOsErrorCode() {
        val state = RemoteControlState()
        val seq = state.confirmLock()!!

        state.onLockAck(seq, ok = false, errorCode = "INTERNAL", message = "LockWorkStation failed", lockError = 5)

        assertFalse(state.lockRequested)
        val banner = state.snapshot().banner ?: error("失败必须有提示条")
        assertTrue(banner.contains("锁屏失败"))
        assertTrue(banner.contains("5"))  // 具体错误码：排查方向只有它给得出来
    }

    @Test
    fun lock_staleAckIsIgnored() {
        val state = RemoteControlState()
        val seq = state.confirmLock()!!

        state.onLockAck(seq + 99, ok = true, errorCode = "", message = "", lockError = 0)

        assertFalse("迟到的旧 ack 不许改写状态", state.lockRequested)
        assertEquals(seq, state.pendingLockSeq)
        assertTrue(state.snapshot().lockBusy)
    }

    @Test
    fun lock_timeoutReportsNoResponse() {
        val state = RemoteControlState()
        val seq = state.confirmLock()!!

        assertFalse(state.onTimeout(seq + 1))
        assertTrue(state.onTimeout(seq))

        assertNull(state.pendingLockSeq)
        val banner = state.snapshot().banner ?: error("超时必须说出来")
        assertTrue(banner.contains("没有响应"))
        // 超时不是「已锁屏」：状态必须仍然允许用户再试一次。
        assertFalse(state.lockRequested)
        assertEquals(RemoteControlState.LockTap.NeedsConfirm, state.lockTap())
    }

    @Test
    fun peerError_saysVersionUnsupportedWhileWaiting() {
        val state = RemoteControlState()
        state.confirmLock()!!

        state.onPeerError("VERSION_UNSUPPORTED", "unsupported session message")

        assertNull(state.pendingLockSeq)
        val banner = state.snapshot().banner ?: error("版本不支持必须说出来")
        assertTrue(banner.contains("版本"))
        assertFalse(state.lockRequested)
    }

    @Test
    fun peerError_isIgnoredWhenNothingIsPending() {
        val state = RemoteControlState()

        state.onPeerError("VERSION_UNSUPPORTED", "from some other subsystem")

        // 与本次点击无关的会话错误不许抢提示条：否则别的问题会伪装成「锁屏坏了」。
        assertNull(state.snapshot().banner)
    }

    @Test
    fun privacy_tapTargetsInverseOfActualState() {
        val state = RemoteControlState()

        val first = state.privacyTap()!!
        assertTrue(first.enabled)
        assertTrue(state.snapshot().privacyBusy)
        // 在途时再点不产生第二个请求（两条 ack 会把状态写上两次）。
        assertNull(state.privacyTap())

        state.onPrivacyAck(first.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")

        val second = state.privacyTap()!!
        assertFalse("当前是开，下一次点击必须关", second.enabled)
        assertTrue(second.seq > first.seq)
    }

    @Test
    fun privacy_ackOk_showsOnAndOff() {
        val state = RemoteControlState()
        val on = state.privacyTap()!!
        state.onPrivacyAck(on.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")

        assertTrue(state.privacyOn)
        assertFalse(state.privacyDegraded)
        assertEquals("隐私屏·开", state.snapshot().privacyLabel)
        val banner = state.snapshot().banner ?: error("开启也要有状态说明")
        assertTrue(banner.contains("远端画面照常"))

        val off = state.privacyTap()!!
        state.onPrivacyAck(off.seq, ok = true, enabled = false, captureExcluded = false, errorCode = "", message = "")

        assertFalse(state.privacyOn)
        assertEquals("隐私屏", state.snapshot().privacyLabel)
        assertTrue((state.snapshot().banner ?: "").contains("已关闭"))
    }

    @Test
    fun privacy_degradedIsNotReportedAsSuccess() {
        val state = RemoteControlState()
        val req = state.privacyTap()!!

        state.onPrivacyAck(req.seq, ok = true, enabled = true, captureExcluded = false, errorCode = "", message = "")

        // 遮罩确实在（本机黑），但没能从捕获里排除：远端也黑。两条都必须体现出来。
        assertTrue(state.privacyOn)
        assertTrue(state.privacyDegraded)
        assertEquals("隐私屏·降级", state.snapshot().privacyLabel)
        val banner = state.snapshot().banner ?: error("降级必须有提示")
        assertTrue(banner.contains("降级"))
        assertTrue(banner.contains("远端"))
    }

    @Test
    fun privacy_failureKeepsActualState() {
        val state = RemoteControlState()
        val on = state.privacyTap()!!
        state.onPrivacyAck(on.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")

        val off = state.privacyTap()!!
        state.onPrivacyAck(off.seq, ok = false, enabled = false, captureExcluded = false, errorCode = "INTERNAL", message = "cannot hide")

        // 失败时界面必须继续显示**远端实际**的状态（还是开着的）。
        assertTrue(state.privacyOn)
        assertNull(state.pendingPrivacySeq)
        val banner = state.snapshot().banner ?: error("失败必须有提示")
        assertTrue(banner.contains("失败"))
    }

    @Test
    fun dismissBanner_hidesUntilNextChange() {
        val state = RemoteControlState()
        val req = state.privacyTap()!!
        state.onPrivacyAck(req.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")

        state.dismissBanner()
        assertNull(state.snapshot().banner)

        val next = state.privacyTap()!!
        state.onPrivacyAck(next.seq, ok = true, enabled = false, captureExcluded = false, errorCode = "", message = "")
        assertNotNull("新的状态变化要重新显示提示", state.snapshot().banner)
    }

    @Test
    fun sendFailure_isNotReportedAsTimeout() {
        val state = RemoteControlState()
        val seq = state.confirmLock()!!

        state.onSendFailed(seq, "socket closed")

        assertNull(state.pendingLockSeq)
        val banner = state.snapshot().banner ?: error("发不出去必须说出来")
        // 与「远端没响应」区分开：这次的下一步是重连，不是升级远端。
        assertTrue(banner.contains("没有发出去"))
        assertTrue(banner.contains("socket closed"))
        assertFalse(state.lockRequested)
    }

    @Test
    fun peerUnlock_clearsLockRequestedAndSaysControlIsBack() {
        val state = RemoteControlState()
        val lock = state.confirmLock()!!
        state.onLockAck(lock, ok = true, errorCode = "", message = "", lockError = 0)
        assertTrue(state.lockRequested)

        // 宿主推来 unlocked：这是唯一能让按钮复原的信号。
        assertTrue(state.onPeerLockState(locked = false, seq = 5L))
        val snapshot = state.snapshot()
        assertFalse(snapshot.lockRequested)
        assertEquals("锁屏", snapshot.lockLabel)
        assertNotNull(snapshot.banner)
        assertTrue(snapshot.banner!!.contains("解锁"))
        assertEquals(RemoteControlState.BannerKind.Info, snapshot.bannerKind)
        // 复原之后可以再次请求锁屏（按钮不再被 lockRequested 挡住）。
        assertEquals(RemoteControlState.LockTap.NeedsConfirm, state.lockTap())
    }

    @Test
    fun peerLockState_isIdempotentAndDedupesRepeats() {
        val state = RemoteControlState()
        assertTrue(state.onPeerLockState(locked = true, seq = 3L))
        val bannerAfterFirst = state.snapshot().banner

        // 轮询兜底会反复报同一个值：不许改界面、不许重新弹提示条。
        assertFalse(state.onPeerLockState(locked = true, seq = 3L))
        assertFalse(state.onPeerLockState(locked = true, seq = 4L))
        assertEquals(bannerAfterFirst, state.snapshot().banner)

        assertTrue(state.onPeerLockState(locked = false, seq = 5L))
        assertFalse(state.lockRequested)
        // 宿主重启会把 seq 打回 1：这是**新实例**的第一条状态，必须接受 ——
        // 按「更大」判会把锁屏画面下的「已锁屏」丢掉（NYCD-322 实测）。
        assertTrue(state.onPeerLockState(locked = true, seq = 1L))
        assertTrue(state.lockRequested)
        // 同一个 seq 的重传仍然丢弃。
        assertFalse(state.onPeerLockState(locked = false, seq = 1L))
        assertTrue(state.lockRequested)
    }

    @Test
    fun peerLockState_localWinLShowsLockedWithoutAnyRequest() {
        val state = RemoteControlState()
        // 用户直接在被控端键盘上按 Win+L：App 什么都没请求过，也要如实显示「已锁屏」。
        assertTrue(state.onPeerLockState(locked = true, seq = 1L))
        val snapshot = state.snapshot()
        assertTrue(snapshot.lockRequested)
        assertEquals("已锁屏", snapshot.lockLabel)
    }

    @Test
    fun lockShareFailureTurnsIntoAnActionableBanner() {
        val state = RemoteControlState()

        assertTrue(
            state.onLockShareState(
                seq = 1L,
                state = "Failed",
                reason = "ServiceUnavailable",
                message = "",
            ),
        )
        val snapshot = state.snapshot()
        val banner = snapshot.banner ?: error("共享失败必须有提示条")
        // 用户必须知道「黑屏不是断线」以及下一步去哪；只说 reason 等于什么也没说。
        assertEquals(RemoteControlState.BannerKind.Warning, snapshot.bannerKind)
        assertTrue(banner.contains("没起来"))
        assertTrue(banner.contains("本机解锁"))
        assertTrue(banner.contains("远程解锁服务没运行"))

        // 四种原因必须给出四句不同的话：把「服务忙」说成「组件过旧」会让用户白重装一遍。
        val texts = mutableSetOf<String>()
        for (reason in listOf("ServiceUnavailable", "ServiceBusy", "ServiceTooOld", "Local")) {
            val next = RemoteControlState()
            assertTrue(next.onLockShareState(1L, "Failed", reason, "采集初始化失败"))
            texts += next.snapshot().banner!!
        }
        assertEquals(4, texts.size)
    }

    @Test
    fun lockShareSharingAfterFailureClearsItAndStoppedIsQuiet() {
        val state = RemoteControlState()
        assertTrue(state.onLockShareState(1L, "Failed", "ServiceBusy", ""))
        // 共享恢复：提示条改成「可以输入」，且不再是警告色。
        assertTrue(state.onLockShareState(2L, "Sharing", "Ok", ""))
        val snapshot = state.snapshot()
        assertEquals(RemoteControlState.BannerKind.Info, snapshot.bannerKind)
        assertTrue(snapshot.banner!!.contains("已建立"))

        // 正常开始（没失败过）不弹提示：锁状态那条已经说过同样的话，两条会互相顶掉。
        val clean = RemoteControlState()
        assertFalse(clean.onLockShareState(1L, "Sharing", "Ok", ""))

        // 停止不弹提示：解锁由 lock_state 那条负责说。
        val stopped = RemoteControlState()
        assertFalse(stopped.onLockShareState(1L, "Stopped", "Ok", ""))
        assertNull(stopped.snapshot().banner)

        // 迟到的旧状态被丢弃：seq 更小的那条 Failure 不能把「已恢复」覆盖回失败。
        assertFalse(state.onLockShareState(1L, "Failed", "ServiceUnavailable", ""))
        assertTrue(state.snapshot().banner!!.contains("已建立"))
    }

    @Test
    fun privacy_defaultBlockInputIsOn_andTogglingOffChangesNextRequest() {
        val state = RemoteControlState()
        assertTrue("「禁用本地键鼠」默认开", state.blockInputEnabled)

        val first = state.privacyTap()!!
        assertTrue("默认请求必须带 block_input=true", first.blockInput)

        state.onPrivacyAck(
            first.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = true,
            errorCode = "",
            message = "",
        )
        val off = state.privacyTap()!!
        assertFalse("当前是开，下一次点击必须关", off.enabled)
        assertTrue(off.blockInput)
        state.onPrivacyAck(
            off.seq,
            ok = true,
            enabled = false,
            captureExcluded = false,
            inputBlocked = false,
            errorCode = "",
            message = "",
        )
        assertFalse(state.privacyOn)

        // 隐私屏关着时切开关只记偏好，不产生请求。
        assertNull(state.setBlockInput(false))
        assertFalse(state.blockInputEnabled)
        val again = state.privacyTap()!!
        assertTrue(again.enabled)
        assertFalse("关闭开关后请求带 block_input=false", again.blockInput)
    }

    @Test
    fun privacy_setBlockInputWhileOn_resendsWithNewValue() {
        val state = RemoteControlState()
        val on = state.privacyTap()!!
        state.onPrivacyAck(
            on.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = true,
            errorCode = "",
            message = "",
        )

        val update = state.setBlockInput(false)!!
        assertTrue("隐私屏开着时改开关立刻重发（enabled 保持 true）", update.enabled)
        assertFalse(update.blockInput)
        assertTrue(update.seq > on.seq)
        assertNull("在途时再切开关不产生第二个请求", state.setBlockInput(true))

        state.onPrivacyAck(
            update.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = false,
            errorCode = "",
            message = "",
        )
        assertTrue(state.privacyOn)
        assertFalse(state.privacyInputBlocked)
        assertEquals("本地键鼠未禁用", state.inputBlockStatusText())
    }

    @Test
    fun privacy_ackInputBlockedReflectsActualState() {
        val state = RemoteControlState()
        val req = state.privacyTap()!!
        state.onPrivacyAck(
            req.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = true,
            errorCode = "",
            message = "",
        )
        val snapshot = state.snapshot()
        assertTrue(snapshot.privacyInputBlocked)
        assertTrue(snapshot.blockInputEnabled)
        assertEquals("本地键鼠已禁用", state.inputBlockStatusText())
        assertTrue((snapshot.banner ?: "").contains("本地键鼠已禁用"))

        // 钩子装不上：ack 说 input_blocked=false，界面必须如实说未禁用。
        val off = state.privacyTap()!!
        state.onPrivacyAck(
            off.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = false,
            errorCode = "",
            message = "",
        )
        assertFalse(state.privacyInputBlocked)
        assertTrue(state.inputBlockStatusText().contains("本地键鼠未禁用"))
        assertTrue((state.snapshot().banner ?: "").contains("本地键鼠未禁用"))
    }

    @Test
    fun privacy_failureKeepsActualInputBlocked() {
        val state = RemoteControlState()
        val on = state.privacyTap()!!
        state.onPrivacyAck(
            on.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = true,
            errorCode = "",
            message = "",
        )
        val update = state.setBlockInput(false)!!
        state.onPrivacyAck(
            update.seq,
            ok = false,
            enabled = true,
            captureExcluded = true,
            inputBlocked = false,
            errorCode = "INTERNAL",
            message = "hooks failed",
        )
        // 失败时保持远端实际状态：仍显示已禁用。
        assertTrue(state.privacyOn)
        assertTrue(state.privacyInputBlocked)
        assertEquals("本地键鼠已禁用", state.inputBlockStatusText())
    }

    @Test
    fun sessionEnd_resetsEverything() {
        val state = RemoteControlState()
        val on = state.privacyTap()!!
        state.onPrivacyAck(on.seq, ok = true, enabled = true, captureExcluded = false, errorCode = "", message = "")
        val lock = state.confirmLock()!!
        state.onLockAck(lock, ok = true, errorCode = "", message = "", lockError = 0)

        state.onSessionEnded()

        val snapshot = state.snapshot()
        // 宿主要在会话结束时自动撤遮罩，界面必须跟着回到「关」，否则它在描述一个不存在的状态。
        assertFalse(snapshot.privacyOn)
        assertFalse(snapshot.privacyDegraded)
        assertFalse(snapshot.privacyInputBlocked)
        assertFalse(snapshot.lockRequested)
        assertNull(snapshot.banner)
        assertEquals("隐私屏", snapshot.privacyLabel)
        // 序号重新开始：新会话的 ack 不该被当成上一场的迟到应答。
        assertEquals(1L, state.confirmLock())
    }

    @Test
    fun privacy_logsTapBusyAckIgnoredAndBlockInputToggle() {
        val lines = mutableListOf<String>()
        val state = RemoteControlState(log = { lines += it })

        val first = state.privacyTap()!!
        assertEquals(listOf("privacy_tap target=on busy=false"), lines)
        assertNull("在途时再点不产生第二个请求", state.privacyTap())
        assertEquals("privacy_tap target=on busy=true pending_seq=1", lines.last())

        state.onPrivacyAck(
            first.seq + 5,
            ok = true,
            enabled = true,
            captureExcluded = true,
            errorCode = "",
            message = "",
        )
        assertEquals(
            "privacy_ack_ignored seq=6 pending=1 ok=1 enabled=1 capture_excluded=1 input_blocked=0 err=",
            lines.last(),
        )
        assertEquals(first.seq, state.pendingPrivacySeq)

        state.onPrivacyAck(
            first.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = true,
            errorCode = "",
            message = "",
        )
        assertEquals(
            "privacy_ack seq=1 ok=1 enabled=1 capture_excluded=1 input_blocked=1 err=",
            lines.last(),
        )
        assertTrue(state.privacyOn)

        state.onPrivacyAck(99L, ok = true, enabled = false, captureExcluded = false, errorCode = "LATE", message = "")
        assertEquals(
            "privacy_ack_ignored seq=99 pending=none ok=1 enabled=0 capture_excluded=0 input_blocked=0 err=LATE",
            lines.last(),
        )
        assertTrue("迟到的 ack 不改写实际状态", state.privacyOn)

        val update = state.setBlockInput(false)!!
        assertEquals("block_input_toggle enabled=0 busy=false", lines.last())
        assertTrue(update.enabled)
        assertFalse(update.blockInput)

        assertNull("在途时切开关不产生第二个请求", state.setBlockInput(true))
        assertEquals("block_input_toggle enabled=1 busy=true pending_seq=2", lines.last())
        assertFalse("在途时偏好也不许被改写", state.blockInputEnabled)

        state.onPrivacyAck(
            update.seq,
            ok = true,
            enabled = true,
            captureExcluded = true,
            inputBlocked = false,
            errorCode = "",
            message = "",
        )
        val off = state.privacyTap()!!
        assertFalse(off.enabled)
        assertEquals("privacy_tap target=off busy=false", lines.last())
    }

    @Test
    fun privacy_logsTimeoutSendFailurePeerErrorAndSessionEnded() {
        val lines = mutableListOf<String>()

        val timeout = RemoteControlState(log = { lines += it })
        val a = timeout.privacyTap()!!
        assertTrue(timeout.onTimeout(a.seq))
        assertEquals("privacy_timeout seq=1", lines.last())

        val send = RemoteControlState(log = { lines += it })
        val b = send.privacyTap()!!
        send.onSendFailed(b.seq, "socket closed")
        assertEquals("privacy_send_failed seq=1 reason=socket closed", lines.last())
        assertNull(send.pendingPrivacySeq)

        val peer = RemoteControlState(log = { lines += it })
        peer.privacyTap()!!
        peer.onPeerError("VERSION_UNSUPPORTED", "unsupported\nsession message")
        assertEquals(
            "privacy_peer_error seq=1 code=VERSION_UNSUPPORTED msg=unsupported session message",
            lines.last(),
        )
        assertNull(peer.pendingPrivacySeq)

        val ended = RemoteControlState(log = { lines += it })
        val d = ended.privacyTap()!!
        ended.onPrivacyAck(d.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")
        ended.onSessionEnded()
        assertEquals("privacy_session_ended pending=none on=1", lines.last())
        assertFalse(ended.privacyOn)
    }

    @Test
    fun privacy_ackGuardAbsorbsDoubleTapButAllowsDeliberateRetoggle() {
        var now = 1_000L
        val lines = mutableListOf<String>()
        val state = RemoteControlState(
            nowMs = { now },
            ackGuardMs = RemoteControlState.PRIVACY_ACK_GUARD_MS,
            log = { lines += it },
        )
        val on = state.privacyTap()!!
        now += 30
        state.onPrivacyAck(on.seq, ok = true, enabled = true, captureExcluded = true, errorCode = "", message = "")
        now += 120

        assertNull("ack 后紧跟的第二次点击（双击）必须被吸收", state.privacyTap())
        assertEquals("privacy_tap target=off busy=false ignored=ack_guard", lines.last())
        assertTrue("被吸收的点击不能反向发出请求", state.privacyOn)
        assertNull(state.pendingPrivacySeq)

        now += RemoteControlState.PRIVACY_ACK_GUARD_MS
        val off = state.privacyTap()!!
        assertFalse("窗口过后点击照常生效", off.enabled)
        assertEquals("privacy_tap target=off busy=false", lines.last())
    }

    @Test
    fun privacy_failedAckDoesNotStartGuardWindow() {
        var now = 1_000L
        val state = RemoteControlState(nowMs = { now }, ackGuardMs = RemoteControlState.PRIVACY_ACK_GUARD_MS)
        val on = state.privacyTap()!!
        now += 30
        state.onPrivacyAck(
            on.seq,
            ok = false,
            enabled = false,
            captureExcluded = false,
            errorCode = "INTERNAL",
            message = "x",
        )
        now += 10
        val retry = state.privacyTap()
        assertNotNull("失败后允许立刻重试", retry)
        assertTrue(retry!!.enabled)
    }
}
