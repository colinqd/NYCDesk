package com.nycdesk.app.view

/**
 * 媒体授权（NYCD-186）：设置 → 通用里的两个开关，以及被控端页那块**只读**状态。
 *
 * 为什么开关只在设置里：用户前面刚定过「每个设置只有一个可编辑处」。被控端页那块只念状态，
 * 改的地方只有设置里的两个开关；两处读的是同一份 SharedPreferences 值（[KEY_CAMERA] /
 * [KEY_MICROPHONE]）。
 *
 * 安全口径（与桌面端被控端同一句）：
 *   - 关闭时对方的请求会被**明确拒绝**，对方看到「被控端尚未允许…」，不会一直转圈；
 *   - 改完要重启被控才生效（连接建立时读一次）。
 *
 * 纯 Kotlin，零 `android.*`，JVM 单测直接跑。
 */
object MediaConsent {

    const val KEY_CAMERA = "media_allow_camera"
    const val KEY_MICROPHONE = "media_allow_microphone"

    const val SECTION = "媒体支持"

    const val CAMERA_TITLE = "允许主控端查看本机摄像头"
    const val MICROPHONE_TITLE = "允许主控端听本机麦克风"

    /** 关闭时的后果：对方必须看到一条明确的拒绝。 */
    const val DENIED_NOTE = "关闭时对方的请求会被明确拒绝（显示「被控端尚未允许…」），不会一直转圈"

    /** 生效时机：不是即时生效，必须说清。 */
    const val RESTART_NOTE = "改完要重启被控才生效"

    /** 被控端页的唯一出路：去设置里改。 */
    const val CHANGE_IN_SETTINGS = "在设置里改"

    /** 两个开关的初始状态：默认关闭（不给主控端任何默认授权）。 */
    fun default(): Boolean = false

    fun stateText(allowed: Boolean): String = if (allowed) "已允许" else "未允许"

    /** 开关下面那一行说明：关闭时先说拒绝口径，再说生效时机。 */
    fun note(allowed: Boolean): String =
        if (allowed) RESTART_NOTE else "$DENIED_NOTE · $RESTART_NOTE"

    /** 被控端页只读块的两行：标题 → 「状态 + 口径」。与设置里的开关同一份值。 */
    fun readonlyRows(cameraAllowed: Boolean, microphoneAllowed: Boolean): List<Pair<String, String>> =
        listOf(
            CAMERA_TITLE to row(cameraAllowed),
            MICROPHONE_TITLE to row(microphoneAllowed),
        )

    private fun row(allowed: Boolean): String = stateText(allowed) + " · " + note(allowed)
}
