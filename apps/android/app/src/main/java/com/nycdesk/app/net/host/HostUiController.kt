package com.nycdesk.app.net.host

import com.nycdesk.app.net.ConnectCode

/**
 * 被控端的状态机（纯 Kotlin，零 Android 依赖，JVM 单测直接驱动）。
 *
 * 状态与桌面端被控页同一套语义：
 *
 * ```
 * IDLE ──启动(需系统授权)──► CONSENT ──允许──┐
 *  │                                          ▼
 *  └──启动(不需授权)──────────────────────► WAITING ──对端握手成功──► CONTROLLING
 *                                            ▲                          │
 *                                            └────对端断开──────────────┘
 * 任意非 IDLE ──用户断开──► STOPPING ──收尾完成──► IDLE
 * ```
 *
 * 为什么状态机单独成类：它决定"按钮能不能点、界面写什么"，这些正是最容易在真机上
 * 出错的判断。activity 里写 `if (waiting) ...` 无法单测，而这里每条非法转移都能断言
 * "被忽略且状态不变"——例如"正在断开时又点了一次允许被控"不能把服务从收尾流程里拽回来。
 */
class HostUiController {

    enum class State {
        /** 没有在监听，也没有待处理的授权。 */
        IDLE,

        /** 已请求 MediaProjection 授权，等系统对话框结果。 */
        CONSENT,

        /** 监听已开始，等主控端连接。 */
        WAITING,

        /** 一条会话正在进行。 */
        CONTROLLING,

        /** 用户已要求断开，正在释放端口/注入能力。 */
        STOPPING,
    }

    /** 界面一次渲染需要的全部事实。 */
    data class Snapshot(
        val state: State,
        val listeningPort: Int?,
        /** 本次会话的配对码（展示形态）；只在 WAITING/CONTROLLING 有值。 */
        val activePairCode: String?,
        val fingerprintHex: String,
        /** 当前连进来的主控端（设备名/平台），只在 CONTROLLING 有值。 */
        val clientLabel: String?,
        /** 最近一次结果（断线原因、拒绝原因）。 */
        val detail: String?,
        /** 启动失败的原因；非空时界面必须显示。 */
        val failure: String?,
    )

    var state: State = State.IDLE
        private set

    private var listeningPort: Int? = null
    private var activePairCode: String? = null
    private var fingerprint = ""
    private var clientLabel: String? = null
    private var detail: String? = null
    private var failure: String? = null

    fun snapshot(): Snapshot = Snapshot(
        state = state,
        listeningPort = listeningPort,
        activePairCode = activePairCode,
        fingerprintHex = fingerprint,
        clientLabel = clientLabel,
        detail = detail,
        failure = failure,
    )

    fun setFingerprint(hex: String) {
        fingerprint = hex
    }

    /** 启动失败（端口占用、证书不可用、权限缺失）：回到 IDLE 并留下原因。 */
    fun fail(reason: String) {
        state = State.IDLE
        listeningPort = null
        activePairCode = null
        clientLabel = null
        failure = reason
        detail = null
    }

    /**
     * 用户改了启动参数（端口、配对码或连接方式）：旧失败原因不再对应当前输入，清掉它，
     * 红灯回到「未监听」。只在空闲且有失败原因时生效。
     */
    fun clearFailure(): Boolean {
        if (state != State.IDLE || failure == null) return false
        failure = null
        return true
    }

    /** 用户点了「允许被控」，且采集需要系统授权：等对话框。 */
    fun beginConsent(): Boolean {
        if (state != State.IDLE) return false
        state = State.CONSENT
        failure = null
        detail = null
        return true
    }

    /** 用户在系统对话框里拒绝了授权。 */
    fun consentDenied(reason: String): Boolean {
        if (state != State.CONSENT) return false
        state = State.IDLE
        failure = reason
        return true
    }

    /**
     * 开始监听（服务与会话创建已受理）。[code] 是**规范形式**，展示时才分组。
     * 返回 false 表示当前状态不允许（重复点击、正在收尾）。
     */
    fun beginStart(code: String): Boolean {
        // CONSENT 也是合法入口：用户先点了允许（需要屏幕录制授权），系统对话框通过后
        // 才真正建会话。把 CONSENT 排掉会让"需要在启动前授权的设备"永远启动不了。
        if (state != State.IDLE && state != State.CONSENT) return false
        state = State.WAITING
        listeningPort = null
        activePairCode = HostPairCode.display(code)
        clientLabel = null
        failure = null
        detail = "正在启动被控…"
        return true
    }

    /** 端口真的绑上了。 */
    fun listening(port: Int): Boolean {
        if (state != State.WAITING) return false
        listeningPort = port
        detail = null
        return true
    }

    /** 对端完成 SRP 握手，会话进入被控中。 */
    fun clientConnected(label: String): Boolean {
        if (state != State.WAITING) return false
        state = State.CONTROLLING
        clientLabel = label.ifBlank { "一台设备" }
        detail = null
        return true
    }

    /**
     * 会话结束（对端 Bye / 断开 / 采集出错）：**直接回 IDLE**，不留在「等待连接」。
     *
     * 为什么不能回 WAITING：一张 MediaProjection 授权只能服务一条会话，端口虽然还开着，
     * 下一次连接必然被系统拒绝复用同一个 projection。写「等待连接」就是在骗人。回 IDLE 同时
     * 清掉端口与配对码，用户再点「允许被控」会重新走一次屏幕录制授权（[beginConsent] 的入口）。
     */
    fun clientClosed(reason: String): Boolean {
        if (state != State.CONTROLLING) return false
        state = State.IDLE
        listeningPort = null
        activePairCode = null
        clientLabel = null
        failure = null
        detail = reason
        return true
    }

    /** 一次连接被拒（配对码错、协议不符）：监听继续，只更新一行原因。 */
    fun clientRejected(reason: String): Boolean {
        if (state != State.WAITING && state != State.CONTROLLING) return false
        detail = reason
        return true
    }

    /** 用户点了「断开被控」。 */
    fun stopRequested(): Boolean {
        if (state == State.IDLE || state == State.STOPPING) return false
        state = State.STOPPING
        clientLabel = null
        detail = null
        return true
    }

    /** 收尾完成，回到 IDLE。 */
    fun stopped(reason: String?): Boolean {
        if (state != State.STOPPING) return false
        state = State.IDLE
        listeningPort = null
        activePairCode = null
        clientLabel = null
        failure = null
        detail = reason
        return true
    }

    companion object {
        /**
         * 启动前的闸门：没码、码格式不对、端口不合法都返回**可以直接显示给用户**的原因。
         * 返回 null = 可以启动。
         *
         * 没设码要单独说：桌面端同一句「配对码必填」——它是唯一的进门凭证，
         * 点下去只会得到一次 AUTH_FAILED。
         */
        fun startBlock(pairCode: String, portText: String): String? {
            val raw = pairCode.trim()
            if (raw.isEmpty()) return HostTexts.PAIR_CODE_REQUIRED
            val normalized = ConnectCode.normalize(raw)
            if (!ConnectCode.isValid(normalized)) {
                return "配对码格式不对：${ConnectCode.expectedForm()}"
            }
            val port = portText.trim().toIntOrNull()
            if (port == null || port !in 1..65535) return HostTexts.PORT_INVALID
            return null
        }
    }
}

/**
 * 被控端界面的全部文案（一处定义，状态机、通知、报告都从这里取）。
 *
 * 与桌面端口径一致的三句：配对码是唯一进门凭证、媒体授权默认开启、面板只显示事实。
 */
object HostTexts {

    /** 三态主按钮（用户 2026-12-18）：未监听=开启监听（蓝）/ 等待中（红）/ 已连接（绿）。 */
    const val BUTTON_START = "开启监听"
    const val BUTTON_WAITING = "等待连接"
    const val BUTTON_CONNECTED = "连接中"

    /** 停止动作的名字：「断开被控」仍然用在通知、服务与托盘口径上（那三处说的就是断开）。 */
    const val BUTTON_STOP = "断开被控"
    const val BUTTON_STOPPING = "正在停止…"
    const val BUTTON_CONSENT = "等待系统授权…"

    const val LAMP_IDLE = "未监听"
    const val LAMP_WAITING = "等待连接"
    const val LAMP_CONNECTED = "已连接"
    const val LAMP_STOPPING = "正在停止"
    const val LAMP_CONSENT = "等待系统授权"
    const val LAMP_FAILED = "连接失败"

    const val PAIR_CODE_LABEL = "配对码"
    const val PAIR_CODE_HINT = "8 位字母数字；主控端要用它认证"
    const val PORT_LABEL = "本机端口"
    const val PORT_HINT = "例如 7812"
    const val FINGERPRINT_LABEL = "会话指纹（SPKI SHA-256）"
    const val FINGERPRINT_HINT = "主控端会用它核对这台手机的身份"

    const val PAIR_CODE_REQUIRED = "需要先设定配对码——它是唯一的进门凭证。"
    const val PORT_INVALID = "端口必须是 1..65535 的整数。"

    const val NOTIFICATION_TITLE = "NYCDesk 被控中 · 点按断开"
    const val NOTIFICATION_CHANNEL_ID = "nycdesk.host"
    const val NOTIFICATION_CHANNEL_NAME = "被控中"

    const val CAMERA_DENIED = "被控端尚未允许打开摄像头"
    const val MICROPHONE_DENIED = "被控端尚未允许打开麦克风"

    /** 设备未实现但仍需如实回绝时用（不是"没有设备"，也不是链路故障）。 */
    const val CAMERA_UNSUPPORTED = "本端摄像头推流尚未提供"
    const val MICROPHONE_UNSUPPORTED = "本端麦克风推流尚未提供"

    const val CONSENT_DENIED = "没有屏幕录制授权：系统拒绝了这次授权，被控没有启动。"

    fun notificationText(port: Int): String = "端口 $port · 点按断开"

    /**
     * 三态按钮上的字。**只说宿主真实状态**（[HostUiController.State] 由端口绑定与
     * SRP 握手事件驱动），不按点击次数画；再点一次＝停止监听（[HostUiController.stopRequested]）。
     */
    fun buttonLabel(snapshot: HostUiController.Snapshot): String = when (snapshot.state) {
        HostUiController.State.IDLE -> BUTTON_START
        HostUiController.State.CONSENT -> BUTTON_CONSENT
        HostUiController.State.WAITING -> BUTTON_WAITING
        HostUiController.State.CONTROLLING -> BUTTON_CONNECTED
        HostUiController.State.STOPPING -> BUTTON_STOPPING
    }

    /**
     * 连接红绿灯上的词（用户 2026-12-18）：与 [buttonLabel] 读**同一个** state，只换一种说法。
     *
     * 为什么单独一组词而不是复用按钮文字：按钮说的是"按下去会发生什么"（再点一下就是停止），
     * 灯说的是"现在这台手机处于什么相位"。两者必须同源，但不该同字——否则按钮那一格
     * 既要当前状态又要下一步动作，一条文字承担两件事，用户两边都读不准。
     */
    fun lampLabel(snapshot: HostUiController.Snapshot): String =
        if (lampFailed(snapshot)) {
            LAMP_FAILED
        } else {
            when (snapshot.state) {
                HostUiController.State.IDLE -> LAMP_IDLE
                HostUiController.State.CONSENT -> LAMP_CONSENT
                HostUiController.State.WAITING -> LAMP_WAITING
                HostUiController.State.CONTROLLING -> LAMP_CONNECTED
                HostUiController.State.STOPPING -> LAMP_STOPPING
            }
        }

    /** 红灯：空闲但留着一次启动失败原因（启动失败、屏幕录制授权被拒）。 */
    fun lampFailed(snapshot: HostUiController.Snapshot): Boolean =
        snapshot.state == HostUiController.State.IDLE && snapshot.failure != null

    /** 红灯旁那一行失败原因；不是失败态时为 null（灯旁不显示任何文字）。 */
    fun lampReason(snapshot: HostUiController.Snapshot): String? =
        snapshot.failure?.takeIf { lampFailed(snapshot) }

    /**
     * 三态按钮下面那句话：说清"现在在等什么 / 再点一次会发生什么"。
     *
     * 人审 finding 4（NYCD-285）：三态按钮只换颜色与字，按下即断开却没有任何说明；
     * 与桌面被控页的 listenHint 是同一件事（两边都这么写，用户不会以为按错了）。
     */
    fun listenHint(snapshot: HostUiController.Snapshot): String = when (snapshot.state) {
        HostUiController.State.IDLE -> "按当前连接方式开始监听；主控端用上面的配对码接入。"
        HostUiController.State.CONSENT -> "正在等系统的「屏幕录制」授权：允许之后才会开始监听。"
        HostUiController.State.WAITING -> "正在等主控端接入。再点一次按钮 = 停止监听，宿主进程会结束。"
        HostUiController.State.CONTROLLING -> "主控端正在操作这台手机。再点一次按钮 = 结束这次被控。"
        HostUiController.State.STOPPING -> "正在停止监听…"
    }

    /** 按钮的读屏描述：名字 + 这次按下去会发生什么（颜色对读屏用户不存在）。 */
    fun buttonDescription(snapshot: HostUiController.Snapshot): String = when (snapshot.state) {
        HostUiController.State.IDLE -> "开启监听：开始监听本机端口，主控端用配对码接入"
        HostUiController.State.CONSENT -> "等待系统授权：屏幕录制允许后开始监听"
        HostUiController.State.WAITING -> "等待连接：再点一次停止监听"
        HostUiController.State.CONTROLLING -> "连接中：再点一次结束这次被控"
        HostUiController.State.STOPPING -> "正在停止：请稍候"
    }

    fun canStart(snapshot: HostUiController.Snapshot): Boolean = snapshot.state == HostUiController.State.IDLE

    fun canStop(snapshot: HostUiController.Snapshot): Boolean =
        snapshot.state == HostUiController.State.WAITING || snapshot.state == HostUiController.State.CONTROLLING
}
