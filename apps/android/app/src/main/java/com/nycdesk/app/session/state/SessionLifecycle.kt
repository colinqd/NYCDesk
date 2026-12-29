package com.nycdesk.app.session.state

/**
 * 会话生命周期状态机（纯 Kotlin，不碰 android.*）。
 *
 * 为什么单独抽出来：切后台这条路径上有三个判断，只有真机才暴露错在哪——
 * 前台服务必须趁 Activity 还可见时启动（Android 12+ 从后台起前台服务会直接抛
 * `ForegroundServiceStartNotAllowedException`）、会话在后台死掉时界面不能静默黑屏、
 * 回到前台时到底该恢复画面还是该报断开。把它们写成纯函数，JVM 单测先红后绿，
 * 比在真机上切一次后台看现象便宜得多。
 *
 * 阶段只描述「会话」的状态，界面是否可见单独记在 [visible]：会话可以在后台活着
 * （用户切走看一眼消息），也可以在前台活着，两种情况下会话本身是同一件事。
 */
class SessionLifecycle {

    enum class Phase {
        /** 没有会话，也没有在连。 */
        IDLE,

        /** 正在握手。前台服务从这一刻起就要跑：握手可能持续几秒，用户可能中途切走。 */
        CONNECTING,

        /** 会话在线（socket 活着）。 */
        LIVE,

        /** socket 已死，界面需要给明确状态而不是停在最后一帧。 */
        DROPPED,
    }

    /**
     * 状态机给界面的动作。
     *
     * 让状态机返回「该做什么」而不是自己去碰 Service/UI：调用方按返回值执行，
     * 单测就能断言「什么时候起服务、什么时候停服务」，不需要 Android 框架。
     */
    sealed interface Effect {
        /** 启动前台服务（保活 + 通知）。 */
        object StartKeepAlive : Effect

        /** 停止前台服务并撤掉通知。 */
        object StopKeepAlive : Effect

        /** 回到前台且会话仍在：重绘画面（Surface 可能已被系统回收）。 */
        object ResumeVideo : Effect

        /** 会话已死：界面必须显示断线原因与下一步，而不是黑屏。 */
        data class SessionDropped(val reason: String) : Effect
    }

    var phase: Phase = Phase.IDLE
        private set

    /** 界面是否在前台。会话可以活着而界面不在前台。 */
    var visible: Boolean = false
        private set

    /** 断线原因，供界面回前台时重放（[Effect.SessionDropped] 只在转换那一刻发一次）。 */
    var dropReason: String? = null
        private set

    /**
     * 前台服务该不该在跑。
     *
     * 只在 CONNECTING / LIVE 两个阶段为真：DROPPED 之后没有任何东西需要保活，
     * 留着通知只会让用户以为会话还在。
     */
    val keepAliveWanted: Boolean
        get() = phase == Phase.CONNECTING || phase == Phase.LIVE

    /** 用户点了「连接」：起服务，进入握手。已经在连/已在线时重复调用不重复起服务。 */
    fun beginConnect(): List<Effect> {
        if (phase == Phase.CONNECTING || phase == Phase.LIVE) return emptyList()
        phase = Phase.CONNECTING
        dropReason = null
        return listOf(Effect.StartKeepAlive)
    }

    /** 握手失败（地址错、pin 错、信令拒）：服务要停，阶段回到 IDLE。 */
    fun connectFailed(): List<Effect> {
        if (phase != Phase.CONNECTING) return emptyList()
        phase = Phase.IDLE
        return listOf(Effect.StopKeepAlive)
    }

    /** 会话建立（socket 已连上）：服务继续跑，不重复启动。 */
    fun sessionReady(): List<Effect> {
        if (phase != Phase.CONNECTING) return emptyList()
        phase = Phase.LIVE
        return emptyList()
    }

    /** 界面切到后台：服务已经在跑（CONNECTING 时就起了），这里不改服务状态。 */
    fun appBackgrounded(): List<Effect> {
        visible = false
        return emptyList()
    }

    /**
     * 界面回到前台。
     *
     * 会话活着 → 重绘画面；会话已死 → 重放断线原因（断线发生在后台时界面没机会显示，
     * 回前台必须补上，否则用户看到的就是一帧定格的画面）。
     */
    fun appForegrounded(): List<Effect> {
        visible = true
        return when (phase) {
            Phase.LIVE -> listOf(Effect.ResumeVideo)
            Phase.DROPPED -> listOf(Effect.SessionDropped(dropReason ?: DROPPED_FALLBACK_REASON))
            else -> emptyList()
        }
    }

    /** socket 死了（读循环结束、心跳失败、被对端关闭）。停服务并让界面报断开。 */
    fun sessionDied(reason: String): List<Effect> {
        if (phase != Phase.CONNECTING && phase != Phase.LIVE) return emptyList()
        phase = Phase.DROPPED
        dropReason = reason
        return listOf(Effect.StopKeepAlive, Effect.SessionDropped(reason))
    }

    /** 用户主动断开（或界面销毁时收尾）：停服务，回到 IDLE。 */
    fun userDisconnect(): List<Effect> {
        val wasActive = phase != Phase.IDLE
        phase = Phase.IDLE
        dropReason = null
        return if (wasActive) listOf(Effect.StopKeepAlive) else emptyList()
    }

    private companion object {
        /** 兜底文案：DROPPED 阶段必然有原因，取不到时也不能给空字符串。 */
        const val DROPPED_FALLBACK_REASON = "会话已断开"
    }
}
