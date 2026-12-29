package com.nycdesk.app.session.state

/**
 * 「隐私屏时静音被控端」联动（NYCD-468，纯 Kotlin 状态机）。
 *
 * 三条不能退让的纪律：
 *   1. 触发判据是 ack 之后的**实际**隐私屏状态（不是点击）；静音状态未知时等
 *      `host_audio_state` 回执再决定，不盲发。
 *   2. 只恢复**本端联动静音的那一次**：被控端本来就静音的不动，关屏也不取消。
 *   3. 隐私屏还开着时用户手动取消静音（或静音没生效）会清掉「本端联动」标记，
 *      关屏/会话结束不再补发 `unmute`。
 *
 * 单独成类而不是塞进 [SessionControl]：后者的成员函数数量已到 detekt 上限。
 */
class PrivacyMuteLink {

    /** 「隐私屏时静音被控端」开关，默认开。 */
    var enabled: Boolean = true
        private set

    /** 本端联动静音仍然生效（只有这一种会被恢复）。 */
    var owned: Boolean = false
        private set

    private var live: Boolean = false
    private var privacyOn: Boolean = false
    private var waitingHostState: Boolean = false
    private var disengaged: Boolean = false
    private var hostMuted: Boolean? = null
    private var pending: Boolean? = null
    private var problem: String = ""

    /** 会话建立：清掉上一场的联动与静音读数。 */
    fun reset() {
        live = true
        privacyOn = false
        owned = false
        waitingHostState = false
        disengaged = false
        hostMuted = null
        pending = null
        problem = ""
    }

    /** 会话结束/断开：断开前先恢复本端联动静音（会话关了就没通道可发）。 */
    fun onSessionEnded(link: ControlLink?) {
        restore(link)
        live = false
        privacyOn = false
        waitingHostState = false
        disengaged = false
        hostMuted = null
        pending = null
        problem = ""
    }

    /** `host_audio_state` 回执：先更新读数，再按当前隐私屏状态补发/解除联动。 */
    fun onHostAudioState(
        ok: Boolean,
        muted: Boolean,
        errorCode: String,
        message: String,
        link: ControlLink?,
    ) {
        if (ok) {
            hostMuted = muted
            pending = null
            problem = ""
        } else {
            pending = null
            problem = SessionControl.muteProblemText(errorCode, message)
        }
        reconcile(ok, muted, link)
    }

    /** 联动行读数：以 host_audio_state.muted 为准（不是「我发过请求」）。 */
    fun statusText(): String = when {
        problem.isNotEmpty() -> problem
        hostMuted == true -> "被控端扬声器已静音"
        hostMuted == false -> "被控端扬声器未静音"
        pending != null -> if (pending == true) "正在请求静音…" else "正在请求取消静音…"
        else -> "还没收到被控端的静音状态"
    }

    /** 隐私屏实际开/关变化（ack 之后由调用方转发）。开启联动静音，关闭恢复。 */
    fun onPrivacyScreenState(on: Boolean, link: ControlLink?) {
        if (privacyOn == on) return
        privacyOn = on
        if (on) begin(link) else restore(link)
    }

    /** 开关切换：关闭时立刻恢复本端联动静音；开着隐私屏重开要再静音。 */
    fun setEnabled(enabled: Boolean, link: ControlLink?) {
        if (this.enabled == enabled) return
        this.enabled = enabled
        if (!enabled) {
            restore(link)
        } else if (privacyOn && !owned) {
            begin(link)
        }
    }

    private fun begin(link: ControlLink?) {
        disengaged = false
        if (!enabled || !live || problem.isNotEmpty()) return
        val l = link ?: return
        if (pending != null || hostMuted == null) {
            waitingHostState = true
            return
        }
        if (hostMuted == true) return
        sendMute(l)
    }

    private fun sendMute(link: ControlLink) {
        val reason = link.setHostMute(true)
        if (reason != null) {
            problem = reason
            return
        }
        owned = true
        pending = true
    }

    private fun restore(link: ControlLink?) {
        waitingHostState = false
        if (!owned) return
        owned = false
        val l = link ?: return
        if (!live) return
        if (hostMuted == false && pending == null) return
        val reason = l.setHostMute(false)
        if (reason != null) {
            problem = reason
            pending = null
        } else {
            pending = false
        }
    }

    private fun reconcile(ok: Boolean, muted: Boolean, link: ControlLink?) {
        if (!ok) {
            waitingHostState = false
            owned = false
            return
        }
        if (!privacyOn || !enabled) return
        if (waitingHostState) {
            waitingHostState = false
            if (!muted && !disengaged) link?.let { sendMute(it) }
            return
        }
        if (owned && !muted) {
            owned = false
            disengaged = true
        }
    }
}
