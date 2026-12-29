package com.nycdesk.app.protocol

/**
 * 入站会话控制相关消息（schema_rev 12）：两条 ack + session.error。
 *
 * 判别与 native `protocol_dispatch.hpp` 用**同一条**判据：`action` 决定是哪一族，
 * `ok` 是否出现决定是请求还是应答。两端各写一份不同的判据，就是「一条消息在两边被
 * 解释成两件事」的起点 —— 而这里判错的后果是「把 ack 当未知消息回错」，两端互刷错误。
 *
 * 为什么这些类不在 Msg 对象里：Msg 负责**出站**（构造线上 JSON），这里负责**入站**
 * （把一帧 JSON 解成类型）。混在一起后，任何一次出站字段改动都会让人顺手改到解析路径。
 */
sealed class SessionControlAck {
    abstract val seq: Long
    abstract val ok: Boolean
    abstract val errorCode: String
    abstract val message: String

    /** `session.lock_screen_ack`（id=16）。 */
    data class LockScreen(
        override val seq: Long,
        override val ok: Boolean,
        val lockError: Long,
        override val errorCode: String,
        override val message: String,
    ) : SessionControlAck()

    /** `session.privacy_screen_ack`（id=18）。[captureExcluded] 为 false 且 [ok] 时是**降级**。 */
    data class PrivacyScreen(
        override val seq: Long,
        override val ok: Boolean,
        val enabled: Boolean,
        val captureExcluded: Boolean,
        /** schema_rev 38：本地键鼠是否**实际**被禁用（钩子装没装上）；缺省按 false。 */
        val inputBlocked: Boolean,
        override val errorCode: String,
        override val message: String,
    ) : SessionControlAck()

    /**
     * `session.unlock_ack`（id=21，schema_rev 14）。
     *
     * ok=true **只**表示被控端以 WTSSessionInfoEx 确认会话已解锁；false 时 [errorCode] 决定
     * 用户的下一步动作（见 [com.nycdesk.app.session.state.RemoteUnlockState.messageFor]）：
     * 改密码 / 等解锁 / 去开启服务 / 看日志。合成一句「解锁失败」会让用户去重试一个
     * 永远不会成功的口令，而 Windows 的账户锁定策略会把重试变成事故。
     */
    data class Unlock(
        override val seq: Long,
        override val ok: Boolean,
        override val errorCode: String,
        override val message: String,
    ) : SessionControlAck()

    companion object {
        /**
         * 从已解析的 JSON 对象里取一条 ack；不是控制应答就返回 null。
         *
         * `ok` 必须真的是布尔值：C++ 生成物把 required bool 无条件写出去，所以缺 ok 的
         * 对象一定是**请求**（对端在向我们请求锁屏/隐私屏），不能当应答吃进来。
         */
        fun parse(root: Map<*, *>): SessionControlAck? {
            val action = root.str("action") ?: return null
            val ok = root["ok"] as? Boolean ?: return null
            val seq = root.long("seq") ?: return null
            val errorCode = root.str("error_code") ?: ""
            val message = root.str("message") ?: ""
            return when (action) {
                Msg.CONTROL_LOCK_SCREEN -> LockScreen(
                    seq = seq,
                    ok = ok,
                    lockError = root.long("lock_error") ?: 0L,
                    errorCode = errorCode,
                    message = message,
                )
                // capture_excluded 缺省按 false：宁可显示「降级」也不要假装远端画面没事。
                Msg.CONTROL_PRIVACY_SCREEN -> PrivacyScreen(
                    seq = seq,
                    ok = ok,
                    enabled = root["enabled"] as? Boolean ?: false,
                    captureExcluded = root["capture_excluded"] as? Boolean ?: false,
                    inputBlocked = root["input_blocked"] as? Boolean ?: false,
                    errorCode = errorCode,
                    message = message,
                )
                Msg.CONTROL_UNLOCK -> Unlock(
                    seq = seq,
                    ok = ok,
                    errorCode = errorCode,
                    message = message,
                )
                else -> null
            }
        }
    }
}

/**
 * `session.error`（id=10）里本端用得上的字段。
 *
 * 只为一件事存在：老宿主收到不认识的 `session.lock_screen` / `session.privacy_screen`
 * 时会回一条 `VERSION_UNSUPPORTED`（「明确回错，不静默丢弃」），界面要据此说
 * 「远端版本不支持」而不是让用户以为按钮坏了。
 */
data class SessionErrorWire(
    val code: String,
    val message: String,
    val fatal: Boolean,
) {
    companion object {
        fun parse(root: Map<*, *>): SessionErrorWire? {
            if (root.containsKey("action")) return null  // 控制族自己的消息，不是 error
            val code = root.str("code") ?: return null
            return SessionErrorWire(
                code = code,
                message = root.str("message") ?: "",
                fatal = root["fatal"] as? Boolean ?: false,
            )
        }
    }
}

/** 一帧入站 JSON 解出来的「与远端控制有关的事」。其余帧（输入回显、统计）不是它。 */
sealed class RemoteControlInbound {
    data class Ack(val ack: SessionControlAck) : RemoteControlInbound()
    data class PeerError(val error: SessionErrorWire) : RemoteControlInbound()

    /**
     * `session.lock_state`（id=19，schema_rev 13）：被控端推来的**会话锁状态真话**。
     *
     * 为什么这条是「已解锁」的唯一可信信号：它来自宿主的 WTS 通知（拿不到通知时 500ms 轮询），
     * 而「画面又开始出帧」不是 —— 远端前台跑一个全屏黑的应用，帧照样出，拿它当解锁会让
     * 用户点哪儿都没反应，比一直显示「已锁屏」更糟。
     */
    data class LockState(val locked: Boolean, val seq: Long) : RemoteControlInbound()

    /**
     * `session.unlock_service_state`（id=24）：被控端服务的真状态（SCM 实查）。
     *
     * 两个维度分开：[running] 是 SCM 说服务跑没跑，[available] 是此刻能不能真解锁（还要
     * 有人在登录）。合成一个值，界面就只能显示「已停止」或「不可用」中的一种，而两种情形
     * 的下一步动作不同（去开启 / 去登录）。
     *
     * 没有 ok 字段（它是状态，不是应答），所以必须在 [SessionControlAck.parse] 之前判。
     */
    data class UnlockServiceStateInbound(
        val seq: Long,
        val running: Boolean,
        val available: Boolean,
        val reason: String,
    ) : RemoteControlInbound()

    /**
     * `session.lock_share_state`（id=58，schema_rev 32）：锁屏画面共享这一路的状态与失败原因。
     *
     * 为什么必须有它：共享起不来时远端只有**黑屏**，用户的第一反应是「断线了」去重连。
     * [reason] 的四个取值对应四个完全不同的下一步（装/启动服务、等一下、重装、看被控端
     * 日志），文案在 [com.nycdesk.app.session.state.RemoteControlState.onLockShareState]。
     *
     * 判别键是 `action=LockShareState`（不是 `state` 取值）：camera_state 也带 state，
     * 靠取值不相交来分是脆的。缺 reason / 未知取值一律当无关帧，绝不猜成「共享中」。
     */
    data class LockShareState(
        val seq: Long,
        val state: String,
        val reason: String,
        val message: String,
    ) : RemoteControlInbound()

    /**
     * `session.camera_list`（id=32，schema_rev 21）：被控端**自己的**摄像头授权与设备表。
     *
     * 为什么客户端必须读它：`camera_state.state=Denied` 有两种完全不同的成因 —— 被控端没给
     * 授权（`allowed=false`），或它给了授权、但系统/机器策略把摄像头挡住了（Windows 机器级
     * 隐私策略 `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\
     * ConsentStore\webcam=Deny` 实测就是这个表现）。协议里两者都是 `CAMERA_DENIED`，
     * 唯一能分开它们的**如实上报**就是这条 `allowed`。分不开时文案只能猜，而猜错的那一次
     * （2026-12-21 现场）让用户去电脑端开一个本来就开着的开关。
     *
     * 判别键是 `cameras`（只有这条带设备表；`audio_list` 带的是 `devices`）。
     */
    data class CameraList(val allowed: Boolean) : RemoteControlInbound()

    /**
     * `session.camera_state`（id=35，schema_rev 21）：摄像头这一路的状态，拒绝与错误也走这条。
     *
     * 判别不看 `action`（这条没有），而看 `state` 的**取值**落在 CameraStreamState 里：
     * lock_state 也用 `state`，但它的取值是 Locked/Unlocked，两组 wire 名不相交。
     *
     * 麦克风那一路的状态见下面的 [AudioState]。
     */
    data class CameraState(
        val state: String,
        val cameraId: String,
        val errorCode: String,
        val message: String,
    ) : RemoteControlInbound()

    /**
     * `session.audio_state`（id=41，schema_rev 24）：麦克风这一路的状态，拒绝与错误也走这条。
     *
     * **判据是 `sample_rate`，不是 `audio_id`**：`audio_id` 是可选字段，设备未定时（denied /
     * 无设备）生成器会**省略**这个键，拿它做判据会把这两条状态整个吞掉（实测红过：被拒的
     * 请求在主控端显示成"一直在转圈"）。`sample_rate` 只有音频状态带。
     *
     * `asc` 是 Android 建解码器要的 `csd-0`（AudioSpecificConfig）：空的意思是"被控端没给"
     * （旧版本 / 编码器没起来），不能猜一份 —— 猜错只会让对方静默不出声，而那是最难查的一种。
     */
    data class AudioState(
        val state: String,
        val audioId: String,
        val sampleRate: Int,
        val channels: Int,
        val kbps: Int,
        val errorCode: String,
        val message: String,
        val asc: ByteArray,
    ) : RemoteControlInbound()

    /**
     * `session.host_audio_state`（id=47，schema_rev 29）：被控端外放的**真实**静音状态。
     *
     * 判别键是 `muted`（required bool，恒写出，全协议里只有这条带它）。按钮只跟它走，
     * 不做乐观置位 —— 否则一次失败之后按钮就跟对端长期相反，而用户只能靠听来发现。
     */
    data class HostAudioState(
        val seq: Long,
        val ok: Boolean,
        val muted: Boolean,
        val errorCode: String,
        val message: String,
    ) : RemoteControlInbound() {
        /** 被控端**这一版**没有实现（Linux 被控端）：重试无用，界面保持可点但写明不支持。 */
        val unsupported: Boolean get() = errorCode == HostAudioMsg.ERROR_UNSUPPORTED
    }

    companion object {
        /**
         * 解析一帧会话 JSON。不是控制相关的帧返回 null（调用方继续按回显处理）。
         *
         * 先做字符串预筛再 parse：这条函数在输入回显通道上（拖动时 60–120 帧/秒），
         * 每帧都完整解一遍 JSON 是白烧 CPU，而 ack/error 一秒钟最多几条。
         */
        /**
         * 这些键任意一个出现才可能是控制回执；`muted` 只有外放静音那一条带（rev 29），
         * `cameras` 只有摄像头授权表那一条带（rev 21）。
         */
        private val CONTROL_KEYS = listOf("action", "code", "state", "muted", "cameras")

        private fun hasControlKey(text: String): Boolean =
            CONTROL_KEYS.any { text.contains("\"" + it + "\"") }

        fun parse(text: String): RemoteControlInbound? {
            if (!text.startsWith("{")) return null
            if (!hasControlKey(text)) return null
            val root = try {
                Json.parse(text) as? Map<*, *> ?: return null
            } catch (_: Exception) {
                return null
            }
            // muted 全协议唯一：先判它，任何带 muted 的帧都只可能是外放静音状态。
            HostAudioMsg.parseState(root)?.let {
                return HostAudioState(it.seq, it.ok, it.muted, it.errorCode, it.message)
            }
            parseLockShareState(root)?.let { return it }
            parseLockState(root)?.let { return it }
            parseAudioState(root)?.let { return it }
            parseCameraList(root)?.let { return it }
            parseCameraState(root)?.let { return it }
            parseUnlockServiceState(root)?.let { return it }
            SessionControlAck.parse(root)?.let { return Ack(it) }
            SessionErrorWire.parse(root)?.let { return PeerError(it) }
            return null
        }

        /**
         * 摄像头授权表。判据是 `cameras`（只有 camera_list 带设备表；audio_list 带 `devices`）。
         * 缺 `allowed` 按 false（schema 的缺省就是拒绝）—— 但**必须**有 `cameras` 才认这条，
         * 否则一个只有 `allowed` 的陌生帧会被当成「被控端没授权」。
         */
        private fun parseCameraList(root: Map<*, *>): CameraList? {
            if (root["cameras"] !is List<*>) return null
            return CameraList(allowed = root["allowed"] == true)
        }

        /**
         * 摄像头状态。判据是 `state` 的取值能落进 CameraStreamState（与 lock_state 的
         * Locked/Unlocked 不相交），且这条没有 `action`（带 action 的是控制族）。
         * 未知取值一律返回 null：宁可当无关帧，也不许把「不认识的状态」当成「开着」。
         */
        private fun parseCameraState(root: Map<*, *>): CameraState? {
            if (root.containsKey("action")) return null
            val state = root.str("state") ?: return null
            if (!CAMERA_STATES.contains(state)) return null
            return CameraState(
                state = state,
                cameraId = root.str("camera_id") ?: "",
                errorCode = root.str("error_code") ?: "",
                message = root.str("message") ?: "",
            )
        }

        /**
         * 麦克风状态。判据是 `sample_rate`（schema_rev 24 的 audio_state 独有）：`audio_id` 可缺省，
         * 拿它判会把 denied / 无设备两条吞掉。未知取值一律返回 null（宁可当无关帧，也不许把
         * "不认识的状态"当成"开着"）。
         */
        private fun parseAudioState(root: Map<*, *>): AudioState? {
            if (root.containsKey("action")) return null
            // 判据在 AudioMsg 里只有一份（文本与 Map 两个入口共用同一个实现）。
            val parsed = AudioMsg.parseState(root) ?: return null
            return AudioState(
                state = parsed.state,
                audioId = parsed.audioId,
                sampleRate = parsed.sampleRate,
                channels = parsed.channels,
                kbps = parsed.kbps,
                errorCode = parsed.errorCode,
                message = parsed.message,
                asc = parsed.asc,
            )
        }

        /**
         * 锁状态推送。**不认识的 state 取值一律返回 null**（当成与本次功能无关的帧）：
         * 把未知取值当成「解锁」，等于在真正锁着的机器上告诉用户「可以控制了」。
         * 缺 seq 也拒绝 —— 没有序号就无法丢弃迟到的旧状态。
         */
        /**
         * 服务状态。缺 running/available 一律不当状态处理（宁可当作无关帧，也不猜一个
         * 「开着」——那会让用户以为开关有效）。
         */
        private fun parseUnlockServiceState(root: Map<*, *>): UnlockServiceStateInbound? {
            if (root.str("action") != Msg.CONTROL_UNLOCK_SERVICE_STATE) return null
            val seq = root.long("seq") ?: return null
            val running = root["running"] as? Boolean ?: return null
            val available = root["available"] as? Boolean ?: return null
            return UnlockServiceStateInbound(
                seq = seq,
                running = running,
                available = available,
                reason = root.str("reason") ?: "",
            )
        }

        /** 锁屏画面共享的状态（schema_rev 32）。未知取值当无关帧：猜成 Sharing 会让界面在真黑屏时显示「可以输入」。 */
        private fun parseLockShareState(root: Map<*, *>): LockShareState? {
            if (root.str("action") != Msg.CONTROL_LOCK_SHARE_STATE) return null
            val seq = root.long("seq") ?: return null
            val state = root.str("state") ?: return null
            if (!LOCK_SHARE_STATES.contains(state)) return null
            val reason = root.str("reason") ?: return null
            if (!LOCK_SHARE_REASONS.contains(reason)) return null
            return LockShareState(
                seq = seq,
                state = state,
                reason = reason,
                message = root.str("message") ?: "",
            )
        }

        /** LockSharePhase / LockShareReason 的 wire 名（schema [enums]）。 */
        private val LOCK_SHARE_STATES = setOf("Stopped", "Sharing", "Failed")
        private val LOCK_SHARE_REASONS =
            setOf("Ok", "ServiceUnavailable", "ServiceBusy", "ServiceTooOld", "Local")

        private fun parseLockState(root: Map<*, *>): LockState? {
            if (root.str("action") != Msg.CONTROL_LOCK_STATE) return null
            val seq = root.long("seq") ?: return null
            return when (root.str("state")) {
                Msg.LOCK_STATE_LOCKED -> LockState(locked = true, seq = seq)
                Msg.LOCK_STATE_UNLOCKED -> LockState(locked = false, seq = seq)
                else -> null
            }
        }

        /** CameraStreamState 的 wire 名（schema [enums].CameraStreamState）。 */
        internal val CAMERA_STATES = setOf("Starting", "Streaming", "Stopped", "Denied", "Error")
    }
}
