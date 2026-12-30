package com.nycdesk.app.session.state

/**
 * 远程解锁入口的可用性（用户 2026-12-05：底栏「详情」那一格换成「远程解锁」）。
 *
 * 三态是用户点名的那三个：可用 / 服务未运行 / 无交互会话；其余四个是「还不知道」与
 * 「现在不该点」的如实表达 —— 少写任何一个，界面就会把「不知道」画成「可用」。
 */
enum class UnlockGate {
    READY,
    SERVICE_STOPPED,
    NO_INTERACTIVE_SESSION,
    SERVICE_UNKNOWN,
    LOCK_UNKNOWN,
    NOT_LOCKED,
    EXHAUSTED,
    PENDING,
}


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

    /**
     * 锁状态与次数的粗判（**不含**服务可用性）：只描述「锁着、没在途、还有次数」。
     *
     * 入口与发送的唯一判据是 [gate] == READY —— 不要再用它做门禁（NYCD-474 F2）。
     */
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

    /**
     * 宿主推送的会话锁状态。true = 状态有变化。
     *
     * seq 只在**一个宿主实例内**单调递增：宿主重启会从 1 重新数。所以判据不是「更大」而是
     * 「不重复」——同一连接内 TCP 保序，乱序不可能；跨连接的 seq 归零是常态。
     * NYCD-322 实测：宿主重启后 .7 的画面明明是锁屏，`dock_tap=unlock gate=NOT_LOCKED`，
     * 因为跨会话保留的 lastLockSeq 把新实例的第一条状态丢掉了，重启 App 才恢复。
     */
    fun onPeerLockState(locked: Boolean, seq: Long): Boolean {
        if (seq == lastLockSeq) return false
        lastLockSeq = seq
        peerLocked = locked
        // 两个方向都清零：锁屏是新一轮机会，**解锁也是** —— 用户在被控端本机输对了密码，
        // 那几次失败已经属于上一轮，继续占着机会会让按钮永久灰掉（2026-12-22 现场：
        // 3 次用光之后除了本机解锁没有任何合法重置路径）。
        attemptsUsed = 0
        lastAttemptAtMs = 0
        if (locked) {
            lastMessage = null
            lastFailed = false
            unlockedByRemote = false
        }
        return true
    }

    /**
     * 时间窗口重置：距上一次尝试超过 [ATTEMPT_WINDOW_MS] 就把机会还回来。
     *
     * 为什么要有它：3 次是防账户锁定的保守值，但「用光之后永远不能再用」不是保守，
     * 是把功能废掉。用户过一会儿再试是完全正常的（比如先在被控端确认了密码）。
     * 由界面每秒调一次（纯函数，不自己读时钟，单测能钉住）。
     */
    fun resetAttemptsIfStale(nowMs: Long) {
        if (attemptsUsed == 0 || lastAttemptAtMs == 0L) return
        if (nowMs - lastAttemptAtMs >= ATTEMPT_WINDOW_MS) {
            attemptsUsed = 0
            lastAttemptAtMs = 0
        }
    }

    /**
     * 会话结束（用户断开 / 链路死掉 / 换一个被控端）。
     *
     * 为什么必须清 lastLockSeq：解锁机会与锁状态都是**这条会话**的事实。留到下一场会出现
     * 两种谎话 —— 状态停在上一场的「锁着」，以及新宿主实例的 seq=1 被当作迟到旧帧丢弃。
     * 与 `RemoteControlState.onSessionEnded` 同一条纪律（它的清法是同一个教训的另一半）。
     */
    fun onSessionEnded() {
        lastLockSeq = 0L
        peerLocked = null
        pendingSeq = null
        attemptsUsed = 0
        lastMessage = null
        lastFailed = false
        unlockedByRemote = false
        serviceSeq = null
        serviceBusy = false
        serviceRunning = null
        serviceAvailable = false
        serviceReason = ""
    }

    /**
     * 用户点了「解锁」。返回这一帧要用的 seq；null = 现在不许发（给 [gateReason] / [blockedReason]）。
     *
     * 门禁只认 [gate] == READY：服务状态未知 / 已停止 / 无交互会话时一律不分配 seq ——
     * 界面入口（底栏与抽屉）与发送层共用同一条 fail-closed 判据，任何入口绕过 gate 包装
     * 也发不出口令、扣不了次数（NYCD-474 F2）。
     *
     * 空口令直接算一次用法错误但**不消耗机会**：那不是一次尝试，只是一次手滑。
     */
    fun beginAttempt(password: String): Long? {
        if (gate() != UnlockGate.READY) return null
        if (password.isEmpty()) return null
        val seq = nextSeq++
        pendingSeq = seq
        return seq
    }

    /** 发送之后真正记账（发送失败也要把在途清掉，由 [onSendFailed] 处理）。 */
    fun noteAttemptSent(seq: Long, nowMs: Long = 0L) {
        if (pendingSeq != seq) return
        attemptsUsed += 1
        if (nowMs > 0) lastAttemptAtMs = nowMs
    }

    /** 各种「不许发」的原因，直接显示给用户。 */
    fun blockedReason(): String? {
        if (peerLocked == null) return "还没收到被控端的锁屏状态，稍等一秒"
        if (peerLocked == false) return "被控端当前未锁屏，不需要解锁"
        if (attemptsLeft <= 0) return "已用完全部 $MAX_ATTEMPTS 次尝试。请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁 —— 再试只会触发账户锁定"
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
                "请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁"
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

    /**
     * 底栏「远程解锁」这一格现在处于什么状态（[UnlockGate]）。
     *
     * 为什么要有它、而不是让界面直接读 [canAttempt]：`canAttempt` 只回答「锁着没有」，
     * 而用户 2026-12-05 的要求是**服务不可用时要说明原因**。真值有两个来源 ——
     * `session.start.unlock_available`（能力位）与 `unlock_service_state` 的
     * running/available（SCM 实查，NYCD-153 的 `service=… available=…`）—— 后者在本仓库
     * 是**唯一有生产者**的那一份（NYCD-153 报告：`unlock_available` 至今没有生产者），
     * 所以这里以它为准，并把它翻译成用户能照着做的一句话。
     *
     * 顺序是刻意的：先说当下的事实（没锁 / 不知道锁没锁），再说拦路的原因（服务停了 /
     * 没人登录），最后才是次数与在途。反过来的话，用户会在「根本不需要解锁」的时候
     * 被告知「服务已停止」，而那是一条与当下无关的告警。
     */
    fun gate(): UnlockGate = when {
        peerLocked == null -> UnlockGate.LOCK_UNKNOWN
        peerLocked == false -> UnlockGate.NOT_LOCKED
        serviceRunning == false -> UnlockGate.SERVICE_STOPPED
        serviceRunning == true && !serviceAvailable -> UnlockGate.NO_INTERACTIVE_SESSION
        attemptsLeft <= 0 -> UnlockGate.EXHAUSTED
        pendingSeq != null -> UnlockGate.PENDING
        serviceRunning == null -> UnlockGate.SERVICE_UNKNOWN
        else -> UnlockGate.READY
    }

    /**
     * 不可用时的原因（可执行的一句）；可用时返回空串。
     *
     * 每一条都要能照着做：去开服务 / 去被控端登录 / 去本机键盘解锁 / 等一秒。
     * 只说「不可用」等于把用户丢在原地。
     */
    fun gateReason(): String = when (gate()) {
        UnlockGate.READY -> ""
        UnlockGate.LOCK_UNKNOWN -> "还没收到被控端的锁屏状态，稍等一秒"
        UnlockGate.NOT_LOCKED -> "被控端当前未锁屏，不需要解锁"
        UnlockGate.SERVICE_STOPPED ->
            "被控端的远程解锁服务已停止：在「更多 → 解锁服务」里打开它再回来"
        UnlockGate.NO_INTERACTIVE_SESSION ->
            "解锁服务在运行，但被控端此刻没有可登录的会话：需要有人在被控端登录一次"
        UnlockGate.EXHAUSTED ->
            "已用完全部 $MAX_ATTEMPTS 次尝试。请直接在远程的锁屏画面里输入，或在被控端本机键盘上解锁 —— 再试只会触发账户锁定"
        UnlockGate.PENDING -> "正在等待被控端回应"
        UnlockGate.SERVICE_UNKNOWN -> "正在向被控端查询解锁服务状态…"
    }

    /**
     * 底栏那一格的小字（图标下面，最多五六个字）。
     *
     * 「·停 / ·无人」把两个不可用态写在用户眼前：用户不必先点一下才知道服务没跑。
     * 可用时顺带报剩余次数（3 → 2 → 1），那是用户唯一能自己判断「还能试几次」的地方。
     */
    fun gateLabel(): String = when (gate()) {
        UnlockGate.SERVICE_STOPPED -> "解锁·停"
        UnlockGate.NO_INTERACTIVE_SESSION -> "解锁·无人"
        UnlockGate.READY -> "解锁 $attemptsLeft"
        // 用尽时不能只写「解锁」—— 那看起来还能点，点了没反应（2026-12-22 现场）。
        UnlockGate.EXHAUSTED -> "解锁·用尽"
        else -> "解锁"
    }

    private var lastLockSeq: Long = 0L

    /** 上一次真的把口令发出去的时刻（0 = 没有）。见 [resetAttemptsIfStale]。 */
    private var lastAttemptAtMs: Long = 0L

    companion object {
        /** 3 次是刻意的保守值：Windows 默认锁定阈值是 10 次，但那是**别人**的机器诱因。 */
        const val MAX_ATTEMPTS = 3

        /** 尝试预算的时间窗口：超过它就把机会还回来（见 [resetAttemptsIfStale]）。 */
        const val ATTEMPT_WINDOW_MS = 10 * 60 * 1000L

        const val ERROR_WRONG_PASSWORD = "UNLOCK_WRONG_PASSWORD"
        const val ERROR_NOT_LOCKED = "UNLOCK_NOT_LOCKED"
        const val ERROR_UNAVAILABLE = "UNLOCK_UNAVAILABLE"
        const val ERROR_DISABLED = "UNLOCK_DISABLED"
        const val ERROR_CAPABILITY_UNSUPPORTED = "CAPABILITY_UNSUPPORTED"
        const val ERROR_INTERNAL = "INTERNAL"
    }
}
