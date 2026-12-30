package com.nycdesk.app.session.state

/**
 * 在途解锁口令的可擦持有者：明文只在「发出到收到 ack」之间持有。
 *
 * 为什么不是 String 字段：String 不可变，丢掉引用后字符数组仍留在堆上直到 GC；这里存
 * CharArray，[clear] 先把数组填零再丢引用。会话结束（断线 / 主动断开）必须无条件 [clear]，
 * 不能等 ack 或 35s 超时 —— 会话没了就永远不会再有对应 seq 的回包进来（NYCD-474 F3）。
 */
class PendingSecret {
    private var chars: CharArray? = null

    val isHeld: Boolean get() = chars != null

    /** 记下一次在途口令；之前的残留先清零再覆盖。 */
    fun hold(secret: String) {
        clear()
        if (secret.isNotEmpty()) chars = secret.toCharArray()
    }

    /** 取出在途口令的副本（用于成功之后写回 Keystore）；不清除，由结论路径调用 [clear]。 */
    fun reveal(): String? = chars?.concatToString()

    /** 清零并丢引用；可重复调用（会话结束与迟到的 ack/超时可能各调一次）。 */
    fun clear() {
        chars?.fill('\u0000')
        chars = null
    }
}
