package com.nycdesk.app.net.host

interface FrameSource {
    /** 启动采集与编码；每编出一帧调用一次 [sink]。失败经 [onError] 上报（要给原因，不许静默）。 */
    fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit)
    fun stop()
    /** 主控端可以要求降规格（弱网）：宽、帧率、码率。实现方尽力而为，但不许抛。 */
    fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int)
    /** 需要系统权限（MediaProjection）时返回 true，UI 据此先弹授权。 */
    fun needsUserConsent(): Boolean
}

data class EncodedFrame(
    val data: ByteArray,      // Annex-B H.264 码流（与桌面宿主同一格式）
    val keyframe: Boolean,
    val ptsUs: Long,
    val width: Int,
    val height: Int,
    val streamId: Int = 0,    // 0 = 屏幕；1 = 摄像头（沿用桌面口径）
)
