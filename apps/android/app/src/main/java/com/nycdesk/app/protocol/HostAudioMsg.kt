package com.nycdesk.app.protocol

/**
 * 被控端外放静音（schema_rev 29，COL-255）：`session.host_audio` 的构造与
 * `host_audio_state` 的解析。
 *
 * 为什么单独一个文件、与 [AudioMsg] 分开：两件方向相反的事 —— `audio_*` 是「听被控端
 * 的麦克风」，`host_audio*` 是「让被控端**本机的扬声器**安静」。合成一个对象之后，
 * 任何一次动作都会顺手改到另一侧的状态，而用户对两者的理解完全不同（关本端播放不会让
 * 对面房间安静下来）。
 *
 * 判别与 native `protocol_dispatch.hpp` 同一条判据：
 *   * 请求 `host_audio`：`action` 取值落在 HostAudioAction（Mute/Unmute）；
 *   * 回包 `host_audio_state`：`muted` —— 全协议里只有这条带它（required bool，恒写出）。
 */
object HostAudioMsg {
    const val ACTION_MUTE = "Mute"
    const val ACTION_UNMUTE = "Unmute"

    const val ERROR_UNSUPPORTED = "HOST_AUDIO_UNSUPPORTED"
    const val ERROR_FAILED = "HOST_AUDIO_FAILED"

    /** 请求。[seq] 由调用方单调递增，回包原样带回。 */
    fun request(muted: Boolean, seq: Long): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "action" to if (muted) ACTION_MUTE else ACTION_UNMUTE,
                "seq" to seq,
            ),
        )

    /**
     * 一条 `host_audio_state`。
     *
     * [haveState] 在一份数据类里恒为 true —— 这条消息本身就是"被控端报过一次真值"的证据；
     * 界面在没收到任何一条之前必须显示"未知"，不能默认"未静音"（那是猜的）。
     */
    data class State(
        val seq: Long,
        val ok: Boolean,
        val muted: Boolean,
        val errorCode: String,
        val message: String,
    ) {
        val unsupported: Boolean get() = errorCode == ERROR_UNSUPPORTED
    }

    /** 解析已解好的 Map（[RemoteControlInbound] 用它，避免同一帧被解析两次）。 */
    fun parseState(root: Map<*, *>): State? {
        // 判别键：muted（见文件头）。没有它就不是这条消息 —— 宁可当无关帧。
        val muted = root["muted"] as? Boolean ?: return null
        return State(
            seq = (root["seq"] as? Number)?.toLong() ?: 0L,
            ok = root["ok"] as? Boolean ?: false,
            muted = muted,
            errorCode = root["error_code"] as? String ?: "",
            message = root["message"] as? String ?: "",
        )
    }
}
