package com.nycdesk.app.session

import com.nycdesk.app.session.state.*

/**
 * 记录型媒体发送端：四条媒体通道只记「发了什么」，发送结果由用例逐条给（null = 已发出）。
 *
 * 为什么抽出来：`MediaSwitchTest` / `SessionMediaLinkTest` / `SessionControlTest` 各写过一遍
 * 同样四个方法，返回值的含义（"发出去 / 失败文案"）也各写一遍；同一个记录口径只留一处，
 * 三个用例里「发了什么」才是同一份证据。
 */
open class RecordingMediaLink(
    var cameraStartResult: String? = null,
    var cameraStopResult: String? = null,
    var audioStartResult: String? = null,
    var audioStopResult: String? = null,
) : MediaLink, SessionMediaSender {

    val sent = mutableListOf<String>()

    /** 静音通道的回执（`null` = 发出去了）；与媒体四条同一口径。 */
    var muteResult: String? = null

    override fun startCamera(): String? {
        sent += "camera_start"
        return cameraStartResult
    }

    override fun stopCamera(cameraId: String): String? {
        sent += "camera_stop:$cameraId"
        return cameraStopResult
    }

    override fun startAudio(): String? {
        sent += "audio_start"
        return audioStartResult
    }

    override fun stopAudio(audioId: String): String? {
        sent += "audio_stop:$audioId"
        return audioStopResult
    }

    override fun setHostAudioMuted(muted: Boolean, seq: Long): String? {
        sent += "host_audio:" + if (muted) "mute" else "unmute"
        return muteResult
    }
}
