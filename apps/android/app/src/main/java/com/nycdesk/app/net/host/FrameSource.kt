package com.nycdesk.app.net.host

/**
 * 被控端的画面来源（接口由会话宿主定义，采集/编码实现由 media 层提供）。
 *
 * 这一层只认识「一帧已经编好的 Annex-B H.264」。它不知道屏幕、不知道 MediaProjection、
 * 也不知道编码器——那些都属于实现方。会话宿主只负责把 [EncodedFrame] 装进媒体包送回主控端。
 *
 * 失败必须走 [start] 的 `onError`：采集被系统撤销（MediaProjection.Callback）、编码器建不起来、
 * 设备不支持，都必须给一句能直接显示给用户的原因。静默黑屏是最不可接受的失败形态——
 * 主控端会一直等一帧永远不来的画面，而本端界面一切正常。
 */
interface FrameSource {

    /** 启动采集与编码；每编出一帧调用一次 [sink]。失败经 [onError] 上报（要给原因，不许静默）。 */
    fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit)

    fun stop()

    /** 主控端可以要求降规格（弱网）：宽、帧率、码率。实现方尽力而为，但不许抛。 */
    fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int)

    /** 需要系统权限（MediaProjection）时返回 true，UI 据此先弹授权。 */
    fun needsUserConsent(): Boolean
}

/**
 * 一帧编码后的画面。
 *
 * [data] 是 Annex-B 码流（与桌面宿主同一格式，`native/common/src/media/video_wire.cpp`）；
 * [keyframe] 决定媒体头的 Keyframe 标志位——组帧方要靠它决定丢帧后能不能恢复；
 * [ptsUs] 是采集侧单调时钟（微秒），宿主按 1000:1 折成媒体头的毫秒时间戳。
 *
 * [streamId] 沿用桌面口径：0 = 屏幕，1 = 摄像头。摄像头那一路由实现方自己填，
 * 宿主不改这个值、也不猜它是哪一路。
 */
data class EncodedFrame(
    val data: ByteArray,      // Annex-B H.264 码流（与桌面宿主同一格式）
    val keyframe: Boolean,
    val ptsUs: Long,
    val width: Int,
    val height: Int,
    val streamId: Int = 0,    // 0 = 屏幕；1 = 摄像头（沿用桌面口径）
)
