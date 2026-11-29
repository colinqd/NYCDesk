package com.nycdesk.app.session

/**
 * 远程解锁的界面状态机（纯 Kotlin，零 `android.*` 依赖，JVM 单测钉住每一次迁移）。
 *
 * 为什么这些判断必须在这里而不是散在对话框回调里，和三件「看起来对」的事有关：
 *
 *  1. **重试上限 3 次，且不自动重试。** Windows 的账户锁定策略会因连续错误口令把账户锁掉，
 *     那是一个用户第二天到公司才发现的事故。所以每一次发送都是用户手动点的，而且到一个
 *     很小的次数就停手，并把「不要再试」写在界面上。
 *  2. **只有宿主说「锁着」时才允许发口令。** 口令会打到当前桌面上（用户正在用的那个）。
 *     锁状态来自宿主的 WTS 通知（`peerLocked`），不是「画面黑」——远端跑个全屏黑应用，
 *     画面也黑。状态未知时一律不许发。
 *  3. **失败必须分类。** 口令被拒 / 不是锁屏态 / 服务不可用 / 用户关掉了服务，对应四种完全
 *     不同的下一步；合成一句「解锁失败」会让人反复重试一个永远不会成功的口令。
 */
class RemoteUnlockState(private var nextSeq: Long = 5000L) {

    /** 会话锁状态（由宿主推送）。null = 还没收到过。 */
    var peerLocked: Boolean? = null
        private set

    /** 用户的解锁入口是否可用：只有确认「锁着」时才可用。 */
    val canAttempt: Boolean get() = peerLocked == true && pendingSeq == null && attemptsLeft > 0

    /** 已经用掉的机会（每次真的把口令发出去算一次）。 */
    var attemptsUsed: Int = 0
        private set

    val maxAttempts: Int = MAX_ATTEMPTS
    val attemptsLeft: Int get() = (MAX_ATTEMPTS - attemptsUsed).coerceAtLeast(0)

    /** 在途请求的 seq；null = 没有在途请求。 */
    var pendingSeq: Long? = null
        private set

    /** 最近一次结论（可读文案）。null = 还没有结论。 */
    var lastMessage: String? = null
        private set
    var lastFailed: Boolean = false
        private set

    /** 最近一次宿主确认解锁的时间点（用于「已解锁」提示）；null = 没成功过。 */
    var unlockedByRemote: Boolean = false
        private set

    /** 服务状态：running = SCM 真值，available = 此刻能不能真解锁。 */
    var serviceRunning: Boolean? = null
        private set
    var serviceAvailable: Boolean = false
        private set
    var serviceReason: String = ""
        private set

    /** 服务状态查询 / 切换是否在途（UI 用它压住按钮，避免连点发出一串启停）。 */
    var serviceBusy: Boolean = false
        private set

    private var serviceSeq: Long? = null

    /** 宿主推送的会话锁状态。true = 状态有变化。 */
    fun onPeerLockState(locked: Boolean, seq: Long): Boolean {
        if (seq <= lastLockSeq) return false
        lastLockSeq = seq
        peerLocked = locked
        if (locked) {
            // 新一轮锁屏 = 新一轮机会：锁屏是单程的，之前那几次失败已经是上一个会话的事。
            attemptsUsed = 0
            lastMessage = null
            lastFailed = false
            unlockedByRemote = false
        }
        return true
    }

    /**
     * 用户点了「解锁」。返回这一帧要用的 seq；null = 现在不许发（给 [blockedReason]）。
     *
     * 空口令直接算一次用法错误但**不消耗机会**：那不是一次尝试，只是一次手滑。
     */
    fun beginAttempt(password: String): Long? {
        if (peerLocked != true) return null
        if (pendingSeq != null) return null
        if (attemptsLeft <= 0) return null
        if (password.isEmpty()) return null
        val seq = nextSeq++
        pendingSeq = seq
        return seq
    }

    /** 发送之后真正记账（发送失败也要把在途清掉，由 [onSendFailed] 处理）。 */
    fun noteAttemptSent(seq: Long) {
        if (pendingSeq != seq) return
        attemptsUsed += 1
    }

    /** 各种「不许发」的原因，直接显示给用户。 */
    fun blockedReason(): String? {
        if (peerLocked == null) return "还没收到被控端的锁屏状态，稍等一秒"
        if (peerLocked == false) return "被控端当前未锁屏，不需要解锁"
        if (attemptsLeft <= 0) return "已用完全部 $MAX_ATTEMPTS 次尝试。请在被控端本机键盘上解锁 —— 再试只会触发账户锁定"
        if (pendingSeq != null) return "正在等待被控端回应"
        return null
    }

    /**
     * 收到 unlock_ack。
     *
     * 返回 true 表示这一条确实对应在途请求（调用方据此刷新界面）。**不认识的 seq 一律忽略**：
     * 迟到的 ack 不能改进当前状态（尤其不能把「已失败 2 次」重置成「刚被拒 1 次」）。
     */
    fun onAck(seq: Long, ok: Boolean, errorCode: String, message: String): Boolean {
        if (pendingSeq != seq) return false
        pendingSeq = null
        if (ok) {
            unlockedByRemote = true
            peerLocked = false
            lastFailed = false
            lastMessage = "已在被控端完成解锁"
            return true
        }
        lastFailed = true
        lastMessage = messageFor(errorCode, message)
        return true
    }

    /**
     * 口令被拒时宿主**无法区分**「密码真的错」与「输入没到达登录框」（安全桌面上两者看起来
     * 一样）。所以拒绝文案里必须同时给出这两条出路，否则用户会一直以为是自己打错了。
     */
    fun messageFor(errorCode: String, message: String): String = when (errorCode) {
        ERROR_WRONG_PASSWORD ->
            "口令被拒（剩余 ${attemptsLeft} 次）。若确认密码正确，说明输入没有到达登录框：" +
                "请在被控端本机键盘上解锁"
        ERROR_NOT_LOCKED -> "被控端此刻不是锁屏状态，已拒绝注入"
        ERROR_UNAVAILABLE -> "被控端的远程解锁服务不可用：未安装、未运行或没有交互会话"
        ERROR_DISABLED -> "被控端已在设置里停止远程解锁服务"
        ERROR_CAPABILITY_UNSUPPORTED -> "被控端版本不支持远程解锁（需要 schema_rev 14）"
        ERROR_INTERNAL -> "被控端内部失败：${message.ifEmpty { "请查看被控端日志" }}"
        else -> if (message.isNotEmpty()) message else "解锁失败（$errorCode）"
    }

    /** 发送抛异常：不改失败次数（口令根本没到对端），但要把在途清掉。 */
    fun onSendFailed(seq: Long, reason: String): Boolean {
        if (pendingSeq != seq) return false
        pendingSeq = null
        lastFailed = true
        lastMessage = "发送失败：$reason"
        return true
    }

    /** 超时：既不是成功也不是明确拒绝，绝不能报成成功。 */
    fun onTimeout(seq: Long): Boolean {
        if (pendingSeq != seq) return false
        pendingSeq = null
        lastFailed = true
        lastMessage = "被控端没有在超时前回应（版本过旧或链路已断）"
        return true
    }

    // ---- 服务开关（SCM 启停） ----

    fun beginServiceQuery(): Long {
        val seq = nextSeq++
        serviceSeq = seq
        serviceBusy = true
        return seq
    }

    /** 启停请求。目标状态由调用方写进消息里，这里只负责在途标记与序号。 */
    fun beginServiceSet(): Long {
        val seq = nextSeq++
        serviceSeq = seq
        serviceBusy = true
        return seq
    }

    fun onServiceState(seq: Long, running: Boolean, available: Boolean, reason: String): Boolean {
        if (serviceSeq != null && seq != serviceSeq) return false
        serviceSeq = null
        serviceBusy = false
        serviceRunning = running
        serviceAvailable = available
        serviceReason = reason
        return true
    }

    fun onServiceSendFailed(reason: String): Boolean {
        serviceSeq = null
        serviceBusy = false
        serviceReason = "查询/切换失败：$reason"
        return true
    }

    fun onServiceTimeout(seq: Long): Boolean {
        if (serviceSeq != seq) return false
        serviceSeq = null
        serviceBusy = false
        serviceReason = "被控端没有回应服务状态（版本过旧或链路已断）"
        return true
    }

    /** 开关按钮文案：状态未知时不许写成「开」或「关」。 */
    fun serviceLabel(): String {
        val running = serviceRunning
        if (running == null) return if (serviceBusy) "解锁服务：…" else "解锁服务"
        if (!running) return "解锁服务：已停止"
        if (!serviceAvailable) return "解锁服务：运行中（无交互会话）"
        return "解锁服务：运行中"
    }

    private var lastLockSeq: Long = 0L

    companion object {
        /** 3 次是刻意的保守值：Windows 默认锁定阈值是 10 次，但那是**别人**的机器诱因。 */
        const val MAX_ATTEMPTS = 3

        const val ERROR_WRONG_PASSWORD = "UNLOCK_WRONG_PASSWORD"
        const val ERROR_NOT_LOCKED = "UNLOCK_NOT_LOCKED"
        const val ERROR_UNAVAILABLE = "UNLOCK_UNAVAILABLE"
        const val ERROR_DISABLED = "UNLOCK_DISABLED"
        const val ERROR_CAPABILITY_UNSUPPORTED = "CAPABILITY_UNSUPPORTED"
        const val ERROR_INTERNAL = "INTERNAL"
    }
}
