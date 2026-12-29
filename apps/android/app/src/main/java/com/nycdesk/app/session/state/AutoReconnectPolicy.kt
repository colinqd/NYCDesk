package com.nycdesk.app.session.state

import com.nycdesk.app.net.FirstUseDeclinedException
import com.nycdesk.app.net.LegDeadline
import com.nycdesk.app.net.TlsIdentityChangedException
import com.nycdesk.app.net.TlsPinMismatchException
import java.io.EOFException
import java.net.SocketException
import java.net.SocketTimeoutException
import javax.net.ssl.SSLException

/**
 * 自动重连的纯策略（不碰 android.*）：什么时候允许排一次重连、排第几次、延迟多久。
 *
 * 为什么单独抽出来：触发路有三条（回前台、网络恢复、会话读循环死亡），每条都要过同一组
 * 条件与同一条退避链（1s → 2s → 4s，成功收到帧时归零）。放在 Activity 里只能靠真机点，
 * 抽成纯函数后 JVM 单测就能钉住「前台会话死亡也必须排重连」与「用户主动断开不重连」。
 */
class AutoReconnectPolicy(
    private val maxAttempts: Int = 3,
    private val dedupMs: Long = 2000L,
) {
    /** 触发时刻的四个条件；打包成一个值，避免 schedule 参数列表过长。 */
    data class State(
        val hadSession: Boolean,
        val userClosed: Boolean,
        val connected: Boolean,
        val busy: Boolean,
    )

    var attempts: Int = 0
        private set

    private var lastScheduleAtMs: Long? = null

    /** 新会话已经收到帧：预算与去重窗口都归零，下一次断开重新从 1s 开始。 */
    fun reset() {
        attempts = 0
        lastScheduleAtMs = null
    }

    /**
     * 尝试排一次重连；返回本次延迟（毫秒），null = 这次不排。
     *
     * 去重窗口只拦「同一波触发」：回前台与系统补发的 onAvailable 常在同一瞬间到达，
     * 不去重会把 3 次预算烧在同一家。[fromFailure] = 上一次重连尝试刚失败，必须跳过
     * 去重继续烧下一次预算（否则 1s 后那一次快速失败会把整条退避链断掉）。
     */
    fun schedule(nowMs: Long, state: State, fromFailure: Boolean = false): Long? {
        if (!state.hadSession) return null
        if (state.userClosed) return null
        if (state.connected || state.busy) return null
        if (attempts >= maxAttempts) return null
        val last = lastScheduleAtMs
        if (!fromFailure && last != null && nowMs - last < dedupMs) return null
        lastScheduleAtMs = nowMs
        attempts += 1
        return 1000L shl (attempts - 1)
    }
}

/**
 * 只有网络/传输层的瞬时失败才允许继续烧重连预算（白名单）。
 *
 * 身份、pin、配对码、SRP 这类安全失败必须立刻停手：把它们当成可重试，用户看到的是
 * 三次超时之后的「连接失败」，真正原因被洗掉（NYCD-34/NYCD-40 的同一类病）。
 */
fun isTransientConnectFailure(e: Throwable): Boolean {
    var cause: Throwable? = e
    while (cause != null) {
        // 安全失败优先短路：Conscrypt 可能把 pin 校验异常包在 SSLHandshakeException 里，
        // 先按 SSLException 放行就会把身份失败洗成三次重试。
        if (cause is TlsPinMismatchException ||
            cause is TlsIdentityChangedException ||
            cause is FirstUseDeclinedException
        ) {
            return false
        }
        cause = cause.cause
    }
    cause = e
    while (cause != null) {
        when (cause) {
            is SocketTimeoutException, is SocketException, is SSLException,
            is EOFException, is LegDeadline.Expired -> return true
        }
        cause = cause.cause
    }
    return false
}
