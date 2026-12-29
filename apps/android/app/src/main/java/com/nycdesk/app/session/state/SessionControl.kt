package com.nycdesk.app.session.state

import com.nycdesk.app.protocol.HostAudioMsg

/**
 * 会话控制页（COL-267）：连接成功后的落地页，五条通道各自独立启停。
 *
 * 用户 2026-12-11 的原话有三条：「需要在主控端页面（不是在远控画面），增加单独的远程桌面、
 * 声音、摄像头、静音按钮」「需要连接后不直接进入远程桌面，我点击按钮后再进入」「在不进入远程
 * 桌面的情况下，我可以单独开关远程电脑的声音（mic）、摄像头、静音」；同日追加「文件互传」
 * 作为并列的第五个按钮。
 *
 * 为什么这一段要单独成纯 Kotlin（零 `android.*`）：这五条通道最贵的错法是**互相牵连** ——
 * 点一下画面把声音也打开、退出画面把摄像头关掉、点静音顺手进了画面。这类错法在界面上
 * 一眼看不出来（每条通道单独点都「正常」），只有把「点了什么之后发了什么」逐条钉住才会红。
 * 界面只做两件事：把 [lane] 画成按钮、把点击转发给这里。
 *
 * 三条不能退让的纪律：
 *
 *  1. **连上不等于开了任何一条。** [onSessionReady] 只把状态清成「默认全关」，一条消息都不发
 *     —— 包括画面：视频解码必须等用户点「远程桌面」才起（[desktopOn]）。
 *  2. **每条通道只动自己。** 任何一次 toggle 只碰它自己的那条消息；画面开关不许连带其它四条，
 *     反之亦然（单测逐条断言「发了什么」而不是「状态对不对」—— 状态对而消息多发了同样错）。
 *  3. **三态如实。** 灰 = 不可用且写明原因（对端不支持 / 被拒 / 能力缺失 / 未连接），
 *     不许停在「正在…」转圈；开/关只认对端的回执（`camera_state` / `audio_state` /
 *     `host_audio_state`），点击只算「请求已发出」。
 */
enum class ControlLane(val label: String) {
    DESKTOP("远程桌面"),
    AUDIO("声音"),
    CAMERA("摄像头"),
    MUTE("静音"),
    FILE("文件互传"),
}

/** 按钮三态：灰（不可用，必带原因）/ 关 / 开。 */
enum class LanePhase { UNAVAILABLE, OFF, ON }

/** 一条通道给界面的投影：[hint] 是灰态的原因或开/关的说明，读屏与副标题共用同一句。 */
data class LaneView(
    val lane: ControlLane,
    val phase: LanePhase,
    val hint: String,
)

/**
 * 五条通道的发送端。返回 null = 已发出；返回字符串 = 发不出去的那一句原因（与 [MediaLink]
 * 同一条口径：调用点在点击回调里，抛异常就是把「还没连上」变成一次崩溃）。
 *
 * 继承 [MediaLink] 是刻意的：声音与摄像头必须和会话底栏那两枚开关共用**同一份**状态
 * （[MediaSwitches]），否则控制页写着「声音 已开」、进画面后底栏写着「声音」，同一个会话
 * 两份真相。画面与文件是本地动作（起解码器 / 开面板），没有对应的协议消息。
 */
interface ControlLink : MediaLink {
    fun startDesktop(): String?

    fun stopDesktop(): String?

    fun setHostMute(muted: Boolean): String?

    fun openFiles(): String?

    fun closeFiles(): String?
}

class SessionControl(val switches: MediaSwitches = MediaSwitches()) {

    /** 会话在线。false 时五条通道一律灰态「尚未连接」—— 不假装能开。 */
    var live: Boolean = false
        private set

    /** 画面是否已经进入（视频解码只在这一刻起，见 [toggleDesktop]）。 */
    var desktopOn: Boolean = false
        private set

    /** 文件面板是否展开（它自己就是「文件通道在活动」的本地表现）。 */
    var filesOpen: Boolean = false
        private set

    /** 文件通道被对端明确拒掉的原因；非空 = 这一路灰态，点了也照旧说原因。 */
    var fileProblem: String = ""
        private set

    /** 被控端外放的真实静音状态。null = 还没收到回执（界面必须写「状态未知」，不许猜）。 */
    var hostMuted: Boolean? = null
        private set

    /** 静音通道不可用的原因（`HOST_AUDIO_UNSUPPORTED` / `HOST_AUDIO_FAILED` 等）。 */
    var hostMuteProblem: String = ""
        private set

    /** 已经请求、还没等到回执的那个目标值。只用于「正在请求…」这一句。 */
    private var mutePending: Boolean? = null

    /** 隐私屏静音联动状态机（NYCD-468）：独立成类，见 [PrivacyMuteLink]。 */
    val muteLink = PrivacyMuteLink()

    /**
     * 会话建立：五条通道回到默认全关，**一条消息都不发、画面也不进**。
     *
     * `switches.reset()` 而不是只在新会话里留空：上一场被拒/出错的那一路如果带着
     * DENIED/ERROR 进新会话，控制页第一次出现就已经是灰的，而用户这次什么都还没点。
     *
     * [link] 只用来收掉**上一场留下的画面**：界面预览（[com.nycdesk.app.MainActivity] 的模拟
     * 会话）会直接进画面，模型里也记着 `desktopOn`；新会话落地在控制页，那一块画面必须先下来，
     * 否则用户看到的是上一场的画面，而它已经不属于这条会话。正常连接时 `desktopOn` 早已是
     * false，这一次 stop 不会发生 —— 所以「连上之后一条消息都不发」仍然成立。
     */
    fun onSessionReady(link: ControlLink? = null) {
        val hadPicture = desktopOn
        switches.reset()
        live = true
        desktopOn = false
        filesOpen = false
        fileProblem = ""
        hostMuted = null
        hostMuteProblem = ""
        mutePending = null
        muteLink.reset()
        if (hadPicture) link?.stopDesktop()
    }

    /** 会话结束/断开：五条通道一起回到不可用，不再保留上一场的任何「开」。 */
    fun onSessionEnded(link: ControlLink? = null) {
        // 断开前把本端联动静音恢复掉（会话关了就没通道可发了）。
        muteLink.onSessionEnded(link)
        // 被控端的摄像头授权是**这一场会话**的事实：会话结束就忘掉，下一场重新听它说。
        switches.forgetHostAuthorization()
        live = false
        desktopOn = false
        filesOpen = false
        fileProblem = ""
        hostMuted = null
        hostMuteProblem = ""
        mutePending = null
    }

    /**
     * 远程桌面：进 / 出画面。
     *
     * 只发它自己那一条（起/停解码器）。**不许**顺手打开声音、摄像头、静音或文件 —— 用户的原话
     * 是「点了按钮再进入」，而「进画面」被理解成「开始一场完整会话」正是这一批要修的病。
     */
    fun toggleDesktop(link: ControlLink?): String? {
        if (!live) return NOT_CONNECTED
        val l = link ?: return NOT_CONNECTED
        return if (desktopOn) {
            val reason = l.stopDesktop()
            if (reason == null) desktopOn = false
            reason
        } else {
            val reason = l.startDesktop()
            if (reason == null) desktopOn = true
            reason
        }
    }

    /** 声音（被控端麦克风下行，主控端播放）：只发 `audio_start` / `audio_stop`。 */
    fun toggleAudio(link: ControlLink?): String? {
        if (!live) return NOT_CONNECTED
        return switches.toggleAudio(link)
    }

    /** 摄像头（被控端摄像头下行，主控端预览）：只发 `camera_start` / `camera_stop`。 */
    fun toggleCamera(link: ControlLink?): String? {
        if (!live) return NOT_CONNECTED
        return switches.toggleCamera(link)
    }

    /**
     * 静音（被控端本机扬声器）：只发 `host_audio`。
     *
     * 不做乐观置位：点一下只记 [mutePending]，按钮仍写「关」加一句「正在请求静音…」，
     * 真正的开/关只由 `host_audio_state` 改。一次发送失败或被控端不支持都不能让按钮跟对端
     * 长期相反 —— 那种相反只能靠听去发现。
     */
    fun toggleMute(link: ControlLink?): String? {
        if (!live) return NOT_CONNECTED
        val l = link ?: return NOT_CONNECTED
        if (hostMuteProblem.isNotEmpty()) return hostMuteProblem
        val target = !(hostMuted ?: false)
        val reason = l.setHostMute(target)
        if (reason != null) {
            hostMuteProblem = reason
            return reason
        }
        mutePending = target
        return null
    }

    /** `host_audio_state` 回执：ok 才改真值；不支持/失败原地变灰并写明原因（不许一直转圈）。 */
    fun onHostAudioState(
        ok: Boolean,
        muted: Boolean,
        errorCode: String,
        message: String,
        link: ControlLink? = null,
    ) {
        if (ok) {
            hostMuted = muted
            mutePending = null
            hostMuteProblem = ""
        } else {
            mutePending = null
            hostMuteProblem = muteProblemText(errorCode, message)
        }
        muteLink.onHostAudioState(ok, muted, errorCode, message, link)
    }

    /**
     * 文件互传：展开/收起文件面板。
     *
     * 这一路不需要先进画面，也不发任何会话消息 —— 面板里的「发送文件」才会发 `file_offer`。
     * 对端明确拒掉（`file_reject` 的原因 / 能力缺失）后由 [onFileRejected] 把它变成灰态，
     * 而不是让用户反复点一份永远发不出去的文件。
     */
    fun toggleFiles(link: ControlLink?): String? {
        if (!live) return NOT_CONNECTED
        if (fileProblem.isNotEmpty()) {
            filesOpen = false
            return fileProblem
        }
        val l = link ?: return NOT_CONNECTED
        return if (filesOpen) {
            val reason = l.closeFiles()
            if (reason == null) filesOpen = false
            reason
        } else {
            val reason = l.openFiles()
            if (reason == null) filesOpen = true
            reason
        }
    }

    /** 对端拒收文件：这一路当场变灰，原因写清楚（重试无用，别让人反复点）。 */
    fun onFileRejected(reason: String) {
        fileProblem = reason.ifEmpty { FILE_REJECTED_FALLBACK }
        filesOpen = false
    }

    /**
     * 一条通道的按钮投影。界面按 [LanePhase] 选颜色，按 [LaneView.hint] 写副标题与读屏。
     *
     * 五条通道的规矩是同一条：未连接 = 灰；有原因（不支持/被拒/失败）= 灰 + 原因；否则开/关。
     * 媒体那两路读的是 [MediaSwitches] 的相位 —— 与底栏同一个来源，所以两个页面永远一致。
     * 界面的按钮顺序就是 [ControlLane] 的声明顺序（用户的位置记忆不会跳，与底栏同一条理由）。
     */
    fun lane(lane: ControlLane): LaneView {
        if (!live) return LaneView(lane, LanePhase.UNAVAILABLE, NOT_CONNECTED)
        return when (lane) {
            ControlLane.DESKTOP -> if (desktopOn) {
                LaneView(lane, LanePhase.ON, "已在画面：返回键回控制页，会话与其它通道不变")
            } else {
                LaneView(lane, LanePhase.OFF, "点一下进入画面（现在的会话保持不变）")
            }
            ControlLane.AUDIO -> mediaLane(lane, switches.audio)
            ControlLane.CAMERA -> mediaLane(lane, switches.camera)
            ControlLane.MUTE -> when {
                hostMuteProblem.isNotEmpty() -> LaneView(lane, LanePhase.UNAVAILABLE, hostMuteProblem)
                hostMuted == true -> LaneView(lane, LanePhase.ON, "被控端外放已静音")
                hostMuted == false -> LaneView(lane, LanePhase.OFF, "被控端外放有声：点一下静音")
                mutePending != null -> LaneView(
                    lane,
                    LanePhase.OFF,
                    if (mutePending == true) "正在请求静音…" else "正在请求取消静音…",
                )
                else -> LaneView(lane, LanePhase.OFF, "还没收到被控端的外放状态（点一下请求静音）")
            }
            ControlLane.FILE -> when {
                fileProblem.isNotEmpty() -> LaneView(lane, LanePhase.UNAVAILABLE, fileProblem)
                filesOpen -> LaneView(lane, LanePhase.ON, "文件面板已打开：选文件发送 / 看接收与进度")
                else -> LaneView(lane, LanePhase.OFF, "点一下打开文件面板（不需要进入画面）")
            }
        }
    }

    companion object {
        /** 「还没连上」：不是失败，是当下的事实。与 [MediaSwitches.NOT_CONNECTED] 同一句话。 */
        const val NOT_CONNECTED = "尚未连接，无法开关会话通道"

        const val FILE_REJECTED_FALLBACK = "对端拒收了文件互传（没有给出原因）"

        /**
         * 静音失败的原因：每一条都要能照着做。
         *
         * `HOST_AUDIO_UNSUPPORTED` 是**能力缺失**（Linux 被控端这一版没有实现），重试无用；
         * 其余的下一步是看被控端的音频设备/权限，不是再点一次。两句话必须分开，否则用户会
         * 一直在一条走不通的路上重试。
         */
        fun muteProblemText(errorCode: String, message: String): String = when (errorCode) {
            HostAudioMsg.ERROR_UNSUPPORTED ->
                "被控端这一版没有实现外放静音（" + HostAudioMsg.ERROR_UNSUPPORTED + "），重试无用"
            HostAudioMsg.ERROR_FAILED ->
                "被控端静音失败（" + HostAudioMsg.ERROR_FAILED + "）" +
                    if (message.isNotEmpty()) "：" + message else ""
            else -> if (message.isNotEmpty()) {
                message
            } else {
                "静音失败（" + errorCode.ifEmpty { "对端未给错误码" } + "）"
            }
        }
    }
}

/**
 * 一路媒体开关 → 按钮三态。
 *
 * 放在类外（文件级私有）而不是 [SessionControl] 的方法里：它是一个**无状态**的纯映射，
 * 不碰任何字段；而那个类的成员函数数量是有上限的（detekt TooManyFunctions），
 * 五条通道 + 收发本来就已经到顶。
 */
private fun mediaLane(lane: ControlLane, sw: MediaSwitch): LaneView = when (sw.phase) {
    MediaPhase.ON -> LaneView(lane, LanePhase.ON, sw.hint())
    MediaPhase.OFF -> LaneView(lane, LanePhase.OFF, sw.hint())
    // 「正在开」不是第三态：按钮仍写「关」，副标题说明在等回执，用户不会以为已经开好。
    MediaPhase.STARTING -> LaneView(lane, LanePhase.OFF, sw.hint())
    MediaPhase.DENIED,
    MediaPhase.ERROR,
    MediaPhase.UNSUPPORTED,
    -> LaneView(lane, LanePhase.UNAVAILABLE, sw.hint())
}
