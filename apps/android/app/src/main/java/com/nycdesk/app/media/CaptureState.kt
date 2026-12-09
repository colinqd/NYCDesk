package com.nycdesk.app.media

/**
 * 采集会话的相位（纯 Kotlin，可 JVM 单测）。
 *
 * 存在的理由只有一条：**MediaProjection 会被系统撤销**（用户从通知栏点「停止投屏」、
 * 系统回收后台、家长控制）。撤销之后 `VirtualDisplay` 还在，但不再有帧——如果只捕获异常
 * 就完事，用户看到的是一次「静默黑屏」：主控端认为会话正常，被控端 UI 认为正在共享。
 * 所以撤销必须走一条明确的状态流转，并且**由这一层产生一次上报**，而不是让每个调用点各判一次。
 *
 * 相位语义：
 *   * [CapturePhase.Idle]：还没启动；
 *   * [CapturePhase.Capturing]：授权有效、正在出帧；
 *   * [CapturePhase.Revoked]：授权被系统撤销（[consentRequired] 恒为 true，UI 必须重新弹授权）；
 *   * [CapturePhase.Stopped]：正常停止（本地主动）；
 *   * [CapturePhase.Failed]：启动/编码失败，原因已上报。
 */
enum class CapturePhase { Idle, Capturing, Revoked, Stopped, Failed }

class CaptureState(private val onFailure: (String) -> Unit = {}) {
    var phase: CapturePhase = CapturePhase.Idle
        private set

    /**
     * 「还要不要再要一次系统授权」。只在 [CapturePhase.Revoked] 为 true：
     * 授权一旦被系统撤销就回不来了（同一个 `MediaProjection` 实例永久失效），
     * 上层拿旧对象继续 start 只会再黑一次。
     */
    val consentRequired: Boolean get() = phase == CapturePhase.Revoked

    /** 真的在出帧。上层用它决定「要不要让主控端等」而不是去问 VirtualDisplay。 */
    val isCapturing: Boolean get() = phase == CapturePhase.Capturing

    fun markCapturing(): Boolean {
        if (phase == CapturePhase.Capturing) return false
        phase = CapturePhase.Capturing
        return true
    }

    /**
     * 系统撤销了授权。只在 [CapturePhase.Capturing] 时生效并上报**一次**。
     *
     * 为什么要卡相位：`MediaProjection.Callback.onStop` 与本地 stop 会在收尾时紧挨着触发，
     * 不卡的话一次撤销会被报成两次故障（UI 弹两次「授权已失效」，用户以为程序坏了）。
     */
    fun markProjectionRevoked(): Boolean {
        if (phase != CapturePhase.Capturing) return false
        phase = CapturePhase.Revoked
        onFailure(PROJECTION_REVOKED)
        return true
    }

    /** 本地主动停止。撤销/失败之后再叫 stop 不该把「需要重新授权」这件事洗掉。 */
    fun markStopped(): Boolean {
        if (phase != CapturePhase.Capturing) return false
        phase = CapturePhase.Stopped
        return true
    }

    fun markFailed(reason: String): Boolean {
        if (phase == CapturePhase.Failed) return false
        phase = CapturePhase.Failed
        onFailure(reason)
        return true
    }

    companion object {
        /** 上报文案要能直接给用户看：说清「发生了什么」与「下一步做什么」。 */
        const val PROJECTION_REVOKED = "屏幕共享授权被系统撤销（投屏已停止），需要重新授权后继续"
    }
}
