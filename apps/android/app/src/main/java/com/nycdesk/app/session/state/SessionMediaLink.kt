package com.nycdesk.app.session.state

/**
 * 会话里那五个「往通道里发一条」的动作（`SessionClient` 实现它，单测给假实现）。
 *
 * 为什么要有这一层：发送结果是**三态**的 —— `null` 是「已发出」，字符串是「发不出去的原因」。
 * 而「有没有会话」是另一件事，只能由引用本身回答。两者混在一个 `null` 里，就会出现
 * 「会话在线、请求真的发出去了，界面却报尚未连接」这种自相矛盾的现场。
 */
interface SessionMediaSender {
    fun startCamera(): String?

    fun stopCamera(cameraId: String): String?

    fun startAudio(): String?

    fun stopAudio(audioId: String): String?

    fun setHostAudioMuted(muted: Boolean, seq: Long): String?
}

/**
 * 会话 → 摄像头 / 麦克风 / 对方外放的发送端（控制页与底栏共用同一条会话）。
 *
 * 判据只有**一个**：这里握着的那条会话引用。所以三种结果分得干净：
 *   * 没有会话 → 「尚未连接」（这一条跟着会话生死走，不另存一份标志）；
 *   * 有会话且发出去 → `null`；
 *   * 有会话但发不出去 → 会话自己给的那句原因，原样交给界面。
 *
 * 为什么不能写成 `session?.startCamera() ?: NOT_CONNECTED`：`startCamera()` 成功时返回的
 * 正是 `null`，elvis 会把**每一次成功发送**当成「没连上」。2026-12-12 现场的两次会话里，
 * 用户每点一次「摄像头」，宿主都收到了 `camera_request` 并回了 `camera_state=Streaming`，
 * 而手机上弹的却是「尚未连接，无法开关会话通道」—— 请求发出去了，界面说没连上。
 */
class SessionMediaLink(private val current: () -> SessionMediaSender?) : MediaLink {

    override fun startCamera(): String? = send { it.startCamera() }

    override fun stopCamera(cameraId: String): String? = send { it.stopCamera(cameraId) }

    override fun startAudio(): String? = send { it.startAudio() }

    override fun stopAudio(audioId: String): String? = send { it.stopAudio(audioId) }

    /**
     * 被控端**本机扬声器**静音（`session.host_audio`）。
     *
     * 带 `seq` 是因为被控端按它对应回执；这一层的返回值口径与上面四条完全一样。
     */
    fun setHostMute(muted: Boolean, seq: Long): String? =
        send { it.setHostAudioMuted(muted, seq) }

    private inline fun send(block: (SessionMediaSender) -> String?): String? {
        val session = current() ?: return SessionControl.NOT_CONNECTED
        return block(session)
    }
}
