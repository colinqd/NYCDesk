package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * [CaptureState] 的单测：**这就是「MediaProjection 被系统撤销」那条需求的判据**。
 *
 * 真机上撤销的方式很日常：用户从通知栏点「停止投屏」、系统回收后台进程、企业策略切断录屏。
 * 撤销之后 VirtualDisplay 对象还在但不产帧——如果不走这条状态流转，主控端以为还在流、
 * 被控端 UI 以为还在共享，用户看到的是一次没有任何提示的黑屏。
 */
class CaptureStateTest {

    private val failures = mutableListOf<String>()

    private fun newState() = CaptureState { failures += it }

    @Test
    fun startsIdleAndNotNeedingConsent() {
        val state = newState()
        assertEquals(CapturePhase.Idle, state.phase)
        assertFalse(state.isCapturing)
        assertFalse(state.consentRequired)
        assertTrue(failures.isEmpty())
    }

    @Test
    fun capturingMeansFramesAreFlowing() {
        val state = newState()
        assertTrue(state.markCapturing())
        assertTrue(state.isCapturing)
        assertFalse(state.consentRequired)
        assertFalse(state.markCapturing())
    }

    @Test
    fun revokedProjectsOneFailureAndAsksForConsentAgain() {
        val state = newState()
        state.markCapturing()
        assertTrue(state.markProjectionRevoked())
        assertEquals(CapturePhase.Revoked, state.phase)
        assertEquals(listOf(CaptureState.PROJECTION_REVOKED), failures)
        assertTrue(state.consentRequired)
        assertFalse(state.isCapturing)
    }

    @Test
    fun revocationIsReportedOnlyOnce() {
        // onStop 与本地收尾会紧挨着触发；报两次会让 UI 弹两次「授权已失效」。
        val state = newState()
        state.markCapturing()
        assertTrue(state.markProjectionRevoked())
        assertFalse(state.markProjectionRevoked())
        assertEquals(1, failures.size)
    }

    @Test
    fun revocationBeforeCaptureIsIgnored() {
        val state = newState()
        assertFalse(state.markProjectionRevoked())
        assertEquals(CapturePhase.Idle, state.phase)
        assertTrue(failures.isEmpty())
    }

    @Test
    fun stoppingAfterRevocationKeepsConsentRequired() {
        // 撤销之后的 stop 不能把「需要重新授权」洗掉，否则 UI 会拿一个失效的 projection 再 start 一次。
        val state = newState()
        state.markCapturing()
        state.markProjectionRevoked()
        assertFalse(state.markStopped())
        assertEquals(CapturePhase.Revoked, state.phase)
        assertTrue(state.consentRequired)
        assertEquals(1, failures.size)
    }

    @Test
    fun normalStopDoesNotAskForConsent() {
        val state = newState()
        state.markCapturing()
        assertTrue(state.markStopped())
        assertEquals(CapturePhase.Stopped, state.phase)
        assertFalse(state.consentRequired)
        assertTrue(failures.isEmpty())
        assertFalse(state.markStopped())
    }

    @Test
    fun failureIsReportedWithItsReason() {
        val state = newState()
        assertTrue(state.markFailed("创建虚拟显示器失败"))
        assertEquals(CapturePhase.Failed, state.phase)
        assertEquals(listOf("创建虚拟显示器失败"), failures)
        assertFalse(state.markFailed("又来一次"))
        assertEquals(1, failures.size)
    }

    @Test
    fun restartAfterReConsentIsAllowed() {
        val state = newState()
        state.markCapturing()
        state.markProjectionRevoked()
        assertTrue(state.markCapturing())
        assertTrue(state.isCapturing)
        assertFalse(state.consentRequired)
    }
}
