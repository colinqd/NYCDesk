package com.nycdesk.app.session.state

/**
 * 锁屏 / 隐私屏的界面状态机（纯 Kotlin，零 `android.*` 依赖，JVM 单测钉住每一次迁移）。
 *
 * 为什么这些判断必须在一个可测的类里，而不是写在按钮的点击回调里：这个功能有两处
 * 极易被写错的「看起来对」：
 *   1. **锁屏是单程的**。被控端锁上之后，登录界面在 Winlogon 安全桌面上 —— 远端既截不到
 *      画面也注不进输入，直到有人在本机键盘上解锁。界面必须说这件事，否则用户会以为断线
 *      了去重连，重连之后再锁一次，反复折腾。
 *   2. **隐私屏可能是降级成功的**。遮罩上屏但没能从捕获里排除时（老系统的
 *      WDA_EXCLUDEFROMCAPTURE 不可用），远端看到的也是一片黑。报成「成功」就是骗人，
 *      报成「失败」又会让用户不敢用 —— 只显示「降级：远端也会黑」，与本机实际状态分开说。
 *
 * 时间维度也用序号管理：每条请求带 seq，迟到的 ack 与「根本没回」必须能分开
 * （超时提示与失败提示的处置不同：一个是「远端可能太旧」，一个是「远端拒绝了」）。
 */
class RemoteControlState(
    private var nextSeq: Long = 1L,
    private val nowMs: () -> Long = { 0L },
    private val ackGuardMs: Long = 0L,
    private val log: (String) -> Unit = {},
) {

    /** 锁屏按钮第一次点击的结果：需要二次确认，或忽略（已经锁过 / 正在请求）。 */
    enum class LockTap { NeedsConfirm, Ignored }

    enum class BannerKind { Info, Warning }

    /** 隐私屏按钮的一次切换请求：seq 用于把 ack 对回这一次点击，enabled 是目标状态。 */
    data class PrivacyRequest(val seq: Long, val enabled: Boolean, val blockInput: Boolean)

    /** 界面要读的全部状态。每次迁移后由 [snapshot] 重新取一次，界面不缓存中间值。 */
    data class Snapshot(
        val banner: String?,
        val bannerKind: BannerKind,
        val privacyLabel: String,
        val privacyOn: Boolean,
        val privacyDegraded: Boolean,
        val privacyBusy: Boolean,
        val privacyInputBlocked: Boolean,
        val blockInputEnabled: Boolean,
        val lockRequested: Boolean,
        val lockBusy: Boolean,
    ) {
        /**
         * 锁屏按钮文案。放在这里而不是留在 Activity 里：它是**状态**的一部分
         * （「已锁屏」是单程动作之后唯一诚实的说法），只有放进可测的类里，才有人钉住它。
         */
        val lockLabel: String get() = if (lockRequested) "已锁屏" else "锁屏"
    }

    /** 锁屏：请求已发出但还没有 ack。 */
    var pendingLockSeq: Long? = null
        private set

    /** 隐私屏：请求已发出但还没有 ack。 */
    var pendingPrivacySeq: Long? = null
        private set

    /** 最近一次隐私屏 ack 成功（ok=true）的时刻；用于吸收 ack 后紧跟着的双击抖动。 */
    private var lastPrivacyAckAtMs: Long? = null

    /** 远端已经锁屏（收到 ok=true 的 ack）。会话结束前不会自己恢复。 */
    var lockRequested: Boolean = false
        private set

    /** 隐私屏的**实际**状态（以 ack 为准，不以「我请求了什么」为准）。 */
    var privacyOn: Boolean = false
        private set

    /** 遮罩在，但没能从被控端捕获里排除 —— 远端也会黑。 */
    var privacyDegraded: Boolean = false
        private set

    /** 本地键鼠**实际**是否被禁用（以 ack 的 input_blocked 为准；钩子可能装不上）。 */
    var privacyInputBlocked: Boolean = false
        private set

    /** 「禁用本地键鼠」开关（schema_rev 38，默认开）：决定 privacy_screen 里的 block_input。 */
    var blockInputEnabled: Boolean = true
        private set

    /**
     * 宿主最近一次推送的会话锁状态（true = 此刻锁着）。null = 还没收到过。
     *
     * 「还没收到过」与「收到过 unlocked」必须分开：会话刚建立时宿主会先推一次当前状态，
     * 在那之前界面不许自作主张显示「可控制」。
     */
    var peerLocked: Boolean? = null
        private set

    /** 锁屏画面共享上一次是不是失败（Sharing 到来时据此决定要不要提示「已恢复」）。 */
    private var lockShareFailed: Boolean = false

    private var lastLockShareSeq: Long = 0L

    private var lastPeerLockSeq: Long = 0L

    private var banner: String? = null
    private var bannerKind: BannerKind = BannerKind.Info
    private var bannerDismissed: Boolean = false

    /** 锁屏按钮被点：只决定「要不要弹二次确认」，不产生任何线上动作。 */
    fun lockTap(): LockTap {
        if (lockRequested || pendingLockSeq != null) return LockTap.Ignored
        return LockTap.NeedsConfirm
    }

    /**
     * 二次确认之后真正发请求。返回本次请求的 seq；null = 不该发
     * （已经在请求中 / 已经锁上了 / 会话不在前台）。
     *
     * 为什么必须由状态机发号而不是调用方自己 ++：同一时刻只允许一个在途的锁屏请求，
     * 否则两次点击会产生两条 ack，后到的那条会把前一条的状态覆盖成它自己的结果。
     */
    fun confirmLock(): Long? {
        if (lockRequested || pendingLockSeq != null) return null
        val seq = nextSeq++
        pendingLockSeq = seq
        showBanner("正在请求远端锁屏…", BannerKind.Info)
        return seq
    }

    fun onLockAck(seq: Long, ok: Boolean, errorCode: String, message: String, lockError: Long) {
        val pending = pendingLockSeq ?: return
        if (seq != pending) return  // 迟到的旧 ack：不覆盖当前状态
        pendingLockSeq = null
        if (ok) {
            lockRequested = true
            showBanner(
                "已请求远端锁屏；画面会切到 Windows 锁屏桌面，可直接在画面里输入密码" +
                    "（或点「远程解锁」自动解锁），这不是断线",
                BannerKind.Warning,
            )
        } else {
            val reason = describeFailure(errorCode, message, lockError)
            showBanner("远端锁屏失败：$reason", BannerKind.Warning)
        }
    }

    /** 点隐私屏：立即发出（开关类操作不需要二次确认），返回本次请求。 */
    fun privacyTap(): PrivacyRequest? {
        val pending = pendingPrivacySeq
        val target = !privacyOn
        val targetText = if (target) "on" else "off"
        if (pending != null) {
            log("privacy_tap target=$targetText busy=true pending_seq=$pending")
            return null
        }
        val lastAck = lastPrivacyAckAtMs
        if (ackGuardMs > 0L && lastAck != null && nowMs() - lastAck in 0 until ackGuardMs) {
            log("privacy_tap target=$targetText busy=false ignored=ack_guard")
            return null
        }
        log("privacy_tap target=$targetText busy=false")
        val seq = nextSeq++
        pendingPrivacySeq = seq
        showBanner(if (target) "正在开启隐私屏…" else "正在关闭隐私屏…", BannerKind.Info)
        return PrivacyRequest(seq, target, blockInputEnabled)
    }

    /**
     * 切换「禁用本地键鼠」：隐私屏关着时只记住偏好（下次开启时带上）；开着时立刻重发一次
     * privacy_screen（enabled=true + 新 block_input：从 true 改 false 只撤钩子、遮罩保留）。
     */
    fun setBlockInput(enabled: Boolean): PrivacyRequest? {
        // 在途请求已经带着当时的偏好发出去了：此刻改开关只会让界面与 ack 对不上。
        val pending = pendingPrivacySeq
        if (pending != null) {
            log("block_input_toggle enabled=${bit(enabled)} busy=true pending_seq=$pending")
            return null
        }
        blockInputEnabled = enabled
        log("block_input_toggle enabled=${bit(enabled)} busy=false")
        if (!privacyOn) return null
        val seq = nextSeq++
        pendingPrivacySeq = seq
        showBanner("正在更新隐私屏的本地键鼠设置…", BannerKind.Info)
        return PrivacyRequest(seq, enabled = true, blockInput = enabled)
    }

    /** 本地键鼠读数：按 ack 的 input_blocked 显示实际状态，不按开关回显。 */
    fun inputBlockStatusText(): String = when {
        privacyOn && privacyInputBlocked -> "本地键鼠已禁用"
        privacyOn && blockInputEnabled -> "本地键鼠未禁用（被控端未能拦截）"
        else -> "本地键鼠未禁用"
    }

    @Suppress("LongParameterList") // ack 的字段就是协议那一行，拆成对象只会多一层镜像
    fun onPrivacyAck(
        seq: Long,
        ok: Boolean,
        enabled: Boolean,
        captureExcluded: Boolean,
        inputBlocked: Boolean = false,
        errorCode: String,
        message: String,
    ) {
        val pending = pendingPrivacySeq
        if (pending == null || seq != pending) {
            log(
                "privacy_ack_ignored seq=$seq pending=${pending ?: "none"} ok=${bit(ok)}" +
                    " enabled=${bit(enabled)} capture_excluded=${bit(captureExcluded)}" +
                    " input_blocked=${bit(inputBlocked)} err=$errorCode",
            )
            return
        }
        log(
            "privacy_ack seq=$seq ok=${bit(ok)} enabled=${bit(enabled)}" +
                " capture_excluded=${bit(captureExcluded)} input_blocked=${bit(inputBlocked)}" +
                " err=$errorCode",
        )
        pendingPrivacySeq = null
        if (!ok) {
            // 失败时保持原状态：界面显示的必须是远端**实际**的状态，不是我们想要的。
            showBanner("隐私屏切换失败：${describeFailure(errorCode, message, 0)}", BannerKind.Warning)
            return
        }
        privacyOn = enabled
        privacyDegraded = enabled && !captureExcluded
        privacyInputBlocked = enabled && inputBlocked
        lastPrivacyAckAtMs = nowMs()
        bannerDismissed = false
        val inputNote = when {
            !enabled -> ""
            privacyInputBlocked -> "，本地键鼠已禁用"
            else -> "，本地键鼠未禁用"
        }
        when {
            privacyDegraded ->
                showBanner(
                    "隐私屏已开启（降级）：本机屏幕变黑，但远端画面也会黑（系统不支持捕获排除）$inputNote",
                    BannerKind.Warning,
                )
            privacyOn ->
                showBanner("隐私屏已开启：本机屏幕变黑，远端画面照常可操作$inputNote", BannerKind.Info)
            else -> showBanner("隐私屏已关闭：本机屏幕已恢复", BannerKind.Info)
        }
    }

    /**
     * 被控端推来的会话锁状态（schema_rev 13）。返回 true 表示界面需要重画。
     *
     * 三条规矩：
     *   1. **只有 unlocked 能清 lockRequested**：出帧多少秒都不算（那条路会撒谎）；
     *   2. 幂等：同一个值重复推送不改界面、不重新弹提示条（轮询兜底会反复报同一个值）；
     *   3. seq 去重按「不重复」而不是「更大」：seq 只在一个宿主实例内单调，宿主重启会从 1
     *      重新数，而 lastPeerLockSeq 跨会话保留 —— 按「更大」判会把新实例的第一条状态丢掉
     *      （NYCD-322 实测：重启宿主后画面明明是锁屏，按钮却写着可控制）。
     *      同一连接内 TCP 保序，所以「迟到的旧帧」只可能来自上一个实例，按重复丢弃即可。
     */
    fun onPeerLockState(locked: Boolean, seq: Long): Boolean {
        if (seq == lastPeerLockSeq) return false
        lastPeerLockSeq = seq
        if (peerLocked == locked) return false
        peerLocked = locked
        if (locked) {
            // 本机键盘按 Win+L 也会走到这里：远端确实锁着，按钮就该显示「已锁屏」。
            lockRequested = true
            showBanner(
                "远端已锁屏（可能是本机键盘锁的）：可直接在画面里输入密码解锁，" +
                    "或点「远程解锁」由本机代输",
                BannerKind.Warning,
            )
        } else {
            lockRequested = false
            showBanner("远端已在本机解锁，控制已恢复", BannerKind.Info)
        }
        return true
    }

    /**
     * 宿主的锁屏画面共享状态（`session.lock_share_state`，schema_rev 32）。返回 true = 需要重画。
     *
     * 为什么这条要变成一句能照着做的话：共享起不来时远端**只有黑屏**，用户的第一反应是
     * 断线了去重连。四种原因对应四个不同的动作，只把 reason 原样打在屏幕上等于什么也没说。
     * 「Sharing」只在之前失败过时才提示（正常情况下锁状态那条已经在说「可以直接输密码」），
     * 免得同一件事两条提示条互相顶掉。
     */
    fun onLockShareState(seq: Long, state: String, reason: String, message: String): Boolean {
        if (seq <= lastLockShareSeq) return false
        lastLockShareSeq = seq
        return when (state) {
            "Sharing" -> {
                if (!lockShareFailed) {
                    false
                } else {
                    lockShareFailed = false
                    showBanner("锁屏画面共享已建立：现在可以直接在画面里输入密码", BannerKind.Info)
                    true
                }
            }
            // 解锁/主动停止：由 lock_state 那条负责说「已解锁」，这里不重复弹。
            "Stopped" -> {
                lockShareFailed = false
                false
            }
            else -> {
                lockShareFailed = true
                showBanner("锁屏画面共享没起来：${lockShareReasonText(reason, message)}", BannerKind.Warning)
                true
            }
        }
    }

    /**
     * 失败原因 → 用户能照做的一句话。
     *
     * 每一条都必须给「下一步去哪」，并且说清「画面黑不是断线」—— 用户在这种场景下最容易
     * 做的错事就是反复重连、反复锁屏。
     */
    private fun lockShareReasonText(reason: String, message: String): String = when (reason) {
        "ServiceUnavailable" ->
            "被控端的远程解锁服务没运行（未安装或已停止）。到被控端设置里安装/启动" +
                "「接受远程解锁请求」后再锁一次；修好之前画面是黑的，只能在被控端本机解锁。"
        "ServiceBusy" ->
            "被控端的解锁服务正忙（正在处理另一次解锁或共享）。稍后再锁一次屏，或重连会话" +
                "会重试；这一轮画面仍然是黑的。"
        "ServiceTooOld" ->
            "被控端的解锁服务组件与宿主版本不匹配（过旧）。在被控端重新安装解锁服务后再试。"
        else ->
            if (message.isBlank()) {
                "被控端本侧起不来。画面黑不是断线，可在被控端本机解锁。"
            } else {
                "被控端本侧起不来（$message）。画面黑不是断线，可在被控端本机解锁。"
            }
    }

    /** 远端明确回了错误（典型：老宿主收到不认识的 action，回 VERSION_UNSUPPORTED）。 */
    fun onPeerError(code: String, message: String) {
        val waiting = pendingLockSeq != null || pendingPrivacySeq != null
        // 只有正在等应答时才把错误当「这次请求的答复」。平时的其它会话错误与本功能无关，
        // 抢过来显示会把别的问题伪装成「锁屏坏了」。
        if (!waiting) return
        pendingPrivacySeq?.let { seq ->
            log("privacy_peer_error seq=$seq code=$code msg=${message.replace('\n', ' ')}")
        }
        pendingLockSeq = null
        pendingPrivacySeq = null
        val text = if (code == "VERSION_UNSUPPORTED") {
            "远端版本不支持这个功能（主机需要更新版本）"
        } else {
            "远端拒绝了请求：${code.ifEmpty { "未知错误" }}${if (message.isBlank()) "" else "（$message）"}"
        }
        showBanner(text, BannerKind.Warning)
    }

    /** 等了 [CONTROL_TIMEOUT_MS] 还没 ack。返回 true 表示这次超时确实改了界面。 */
    fun onTimeout(seq: Long): Boolean {
        var changed = false
        if (pendingLockSeq == seq) {
            pendingLockSeq = null
            showBanner("远端没有响应锁屏请求（可能版本过旧或链路已断）", BannerKind.Warning)
            changed = true
        }
        if (pendingPrivacySeq == seq) {
            log("privacy_timeout seq=$seq")
            pendingPrivacySeq = null
            showBanner("远端没有响应隐私屏请求（可能版本过旧或链路已断）", BannerKind.Warning)
            changed = true
        }
        return changed
    }

    /**
     * 请求**根本没发出去**（socket 已断/写失败）。与「发出去了但没回」分开说：
     * 前者的下一步是重连，后者更可能是远端版本太旧。
     */
    fun onSendFailed(seq: Long, reason: String) {
        var text: String? = null
        if (pendingLockSeq == seq) {
            pendingLockSeq = null
            text = "锁屏请求没有发出去：${reason.ifBlank { "链路已断" }}"
        }
        if (pendingPrivacySeq == seq) {
            log("privacy_send_failed seq=$seq reason=${reason.ifBlank { "链路已断" }}")
            pendingPrivacySeq = null
            text = "隐私屏请求没有发出去：${reason.ifBlank { "链路已断" }}"
        }
        if (text != null) showBanner(text, BannerKind.Warning)
    }

    /** 用户点了提示条上的「知道了」。下一条状态变化会重新显示。 */
    fun dismissBanner() {
        bannerDismissed = true
    }

    /**
     * 会话结束（用户断开 / socket 死了）。必须把「隐私屏开着」这类状态清掉：
     * 宿主在会话结束时已经撤掉遮罩，界面继续显示「开」就是在描述一个不存在的状态。
     */
    fun onSessionEnded() {
        log("privacy_session_ended pending=${pendingPrivacySeq ?: "none"} on=${bit(privacyOn)}")
        pendingLockSeq = null
        pendingPrivacySeq = null
        lockRequested = false
        peerLocked = null
        lastPeerLockSeq = 0L
        privacyOn = false
        privacyDegraded = false
        privacyInputBlocked = false
        banner = null
        bannerDismissed = false
        lastPrivacyAckAtMs = null
        nextSeq = 1L
        lockShareFailed = false
        lastLockShareSeq = 0L
    }

    fun snapshot(): Snapshot = Snapshot(
        banner = if (bannerDismissed) null else banner,
        bannerKind = bannerKind,
        privacyLabel = privacyLabel(),
        privacyOn = privacyOn,
        privacyDegraded = privacyDegraded,
        privacyBusy = pendingPrivacySeq != null,
        privacyInputBlocked = privacyInputBlocked,
        blockInputEnabled = blockInputEnabled,
        lockRequested = lockRequested,
        lockBusy = pendingLockSeq != null,
    )

    private fun privacyLabel(): String = when {
        pendingPrivacySeq != null -> "隐私屏…"
        privacyDegraded -> "隐私屏·降级"
        privacyOn -> "隐私屏·开"
        else -> "隐私屏"
    }

    private fun showBanner(text: String, kind: BannerKind) {
        banner = text
        bannerKind = kind
        bannerDismissed = false
    }

    /**
     * 把 ack 的失败原因翻成人话。
     *
     * 优先用 OS 错误码：`CAPABILITY_UNSUPPORTED` 只说明「这个宿主没这条能力」，
     * 而 `lock_error=5`（ERROR_ACCESS_DENIED）说的是「操作系统拒绝了这次锁屏」——
     * 后者才是用户下次排查的方向（比如宿主被起在服务会话里）。
     */
    private fun describeFailure(errorCode: String, message: String, lockError: Long): String {
        if (lockError != 0L) return "系统拒绝（错误码 $lockError）${if (message.isBlank()) "" else "：$message"}"
        if (errorCode == "CAPABILITY_UNSUPPORTED") return "远端没有实现这个功能"
        if (errorCode.isNotEmpty()) return "$errorCode${if (message.isBlank()) "" else "（$message）"}"
        return message.ifBlank { "未知原因" }
    }

    companion object {
        /** 等 ack 的时限。3s 足够一个局域网往返，又短到用户不会以为「没反应就是坏了」。 */
        const val CONTROL_TIMEOUT_MS: Long = 3000L

        /** ack 成功后短暂忽略再次点击的窗口：吸收「以为没点上」的双击，避免刚关又立刻开回去。 */
        const val PRIVACY_ACK_GUARD_MS: Long = 400L
    }
}

private fun bit(value: Boolean): String = if (value) "1" else "0"
