package com.nycdesk.app.session.state

/**
 * 画面页的解码器与光标通道声明状态（纯 Kotlin，零 `android.*`）。
 *
 * 为什么单独抽出来：`pictureDecoderStarted` 以前只在用户主动断开（`leaveSession`）时清，
 * 宿主重启导致会话断开（`sessionDropped`）后它仍是 true，重连进画面时跳过 `startVideoDecoder()`
 * → 不发 `cursor_shape_request(0)` → 宿主光标通道不激活、手机无 `cursor_rx`（NYCD-344 观察 1）。
 * 这里把三件事收成一个状态机：
 *   1. 每段会话只起一次解码器（同一会话退出画面再进不重建）；
 *   2. 会话断开时复位解码器，并记住断开时用户是否在画面页；
 *   3. 重连落地时若上一刻在画面页，自动恢复画面（调用方据此 `enterPictureUi` → `startVideoDecoder`）。
 *
 * 用户主动断开（返回连接页）不恢复画面：COL-267 的「连上不自动进画面」仍然成立。
 */
class PictureSessionState {
    /** 当前会话是否已经起过解码器（= `startVideoDecoder` 已跑过）。 */
    var decoderStarted: Boolean = false
        private set

    /** 会话断开时用户是否在画面页；重连落地时消费一次。 */
    var resumeOnReconnect: Boolean = false
        private set

    private var live: Boolean = false

    /** 会话建立：返回 true = 上一场是在画面页断开的，落地后应自动恢复画面。 */
    fun onSessionReady(): Boolean {
        live = true
        val resume = resumeOnReconnect
        resumeOnReconnect = false
        return resume
    }

    /** 进入画面：返回 true = 本会话第一次进画面，调用方必须 `startVideoDecoder()`（含光标通道声明）。 */
    fun enterPicture(): Boolean {
        if (decoderStarted) return false
        decoderStarted = true
        return true
    }

    /** 退出画面回控制页：同一会话的解码器不拆，但不再自动恢复画面。 */
    fun leavePicture() {
        resumeOnReconnect = false
    }

    /**
     * 会话断开（非用户主动断开）：复位解码器，并记住断开时是否在画面页。
     *
     * 只在会话在线时记录：断线原因会在回前台时重放一次（[SessionLifecycle]），
     * 重放时界面可能已经变了，不能把第一次记下的恢复意图冲掉。
     */
    fun onSessionDropped(inPictureUi: Boolean) {
        if (live) resumeOnReconnect = inPictureUi
        live = false
        decoderStarted = false
    }

    /** 用户主动断开 / 返回连接页：复位一切；下一次连接按 COL-267 落在控制页。 */
    fun onUserDisconnected() {
        live = false
        decoderStarted = false
        resumeOnReconnect = false
    }
}
