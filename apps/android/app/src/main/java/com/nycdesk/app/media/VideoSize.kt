package com.nycdesk.app.media

/** 解码输出的**可见**画面尺寸（已扣掉 stride 对齐/裁剪留下的 padding）。 */
data class VideoSize(val width: Int, val height: Int)

/** 解码输出的可见区域；`right`/`bottom` **含**（与 MediaCodec 的 crop 语义一致）。 */
data class CropRect(val left: Int, val top: Int, val right: Int, val bottom: Int)

/**
 * 由 MediaFormat 的宽高 + crop rect 解出可见尺寸（纯 Kotlin，可 JVM 单测）。
 *
 * 为什么不能直接用 format 的 KEY_WIDTH/KEY_HEIGHT：多数解码器把画面放在一张按宏块
 * 对齐的大 buffer 里（1080p 的帧高常被对齐到 1088），真实可见区域由 crop rect 给出。
 * 拿 format 宽高做 letterbox，比例会差零点几个百分点——单帧看不出来，但落点会稳定地
 * 「总差一点」，而且越靠画面边缘越明显。
 *
 * crop 语义依据 MediaCodec 文档给出的算法：`width = crop-right - crop-left + 1`
 * （右/下边界是**闭区间**，不是常见于其它图形 API 的半开区间）。
 */
object VideoSizeResolver {
    /**
     * @param formatWidth  `MediaFormat.KEY_WIDTH`，缺失或非法时传 <= 0。
     * @param formatHeight `MediaFormat.KEY_HEIGHT`，同上。
     * @param crop         可见区域；null 表示解码器没有报 crop（此时 format 宽高就是可见尺寸）。
     */
    fun resolve(formatWidth: Int, formatHeight: Int, crop: CropRect?): VideoSize? {
        if (crop != null) {
            val w = crop.right - crop.left + 1
            val h = crop.bottom - crop.top + 1
            // crop 自相矛盾（右<左、负偏移）时退回 format 宽高：宁可差几个像素，
            // 也不要拿一个负尺寸把画面算成 0 —— 那看起来像解码器崩了。
            if (crop.left >= 0 && crop.top >= 0 && w > 0 && h > 0) {
                return VideoSize(w, h)
            }
        }
        return if (formatWidth > 0 && formatHeight > 0) VideoSize(formatWidth, formatHeight) else null
    }
}
