package com.nycdesk.app.media

/**
 * 屏幕这一路视频的目标参数：编码宽度上限、帧率、码率。
 *
 * 三个数都来自**对端**：`session.config` 的 `max_width/fps/bitrate_kbps`（三端同一张 profile 表），
 * 主控端按弱网降规格时也走这条。因此每个值都必须过 [sanitized]：
 *   * `0` 在 schema 里表示「这次没带这个字段」，不是「要一个 0 像素/0 帧率的编码器」——
 *     直接拿去 configure 会抛，而抛出来的异常在一个后台线程里最容易变成「画面不动但没报错」；
 *   * 过大值是坏对端或旧版本的对端。`updateQuality` 是协议入口，上限必须在这里夹住，
 *     否则一条 4G 上行会被一口气塞满，表现是「一开高清就卡死」而不是「码率没生效」。
 *
 * 关键帧间隔不跟着 `session.config.keyframe_interval` 走：本端固定 2 秒（见 [KEYFRAME_INTERVAL_SEC]）。
 */
data class VideoQuality(
    val maxWidth: Int = DEFAULT_MAX_WIDTH,
    val fps: Int = DEFAULT_FPS,
    val bitrateKbps: Int = DEFAULT_BITRATE_KBPS,
) {
    fun sanitized(): VideoQuality = VideoQuality(
        maxWidth = if (maxWidth <= 0) DEFAULT_MAX_WIDTH else maxWidth.coerceIn(MIN_MAX_WIDTH, MAX_MAX_WIDTH),
        fps = if (fps <= 0) DEFAULT_FPS else fps.coerceIn(MIN_FPS, MAX_FPS),
        bitrateKbps = if (bitrateKbps <= 0) {
            DEFAULT_BITRATE_KBPS
        } else {
            bitrateKbps.coerceIn(MIN_BITRATE_KBPS, MAX_BITRATE_KBPS)
        },
    )

    companion object {
        /** 与 `protocol/profiles.toml` 的 office profile 同口径（1920×1080@30、8000 kbps），
         *  这样「手机被控端」与「桌面被控端」在同一个会话里的默认画面是可比的两份。 */
        const val DEFAULT_MAX_WIDTH = 1920
        const val DEFAULT_FPS = 30
        const val DEFAULT_BITRATE_KBPS = 8000

        /** 下限对应「能看清一片文字的最小画面」（320 宽）。再小的分辨率连主控端的 UI 都排不下。 */
        const val MIN_MAX_WIDTH = 320

        /** 上限按长边算，2560 已经覆盖 2K 屏；更高的源就只按比例降到这个长边。 */
        const val MAX_MAX_WIDTH = 2560

        const val MIN_FPS = 5
        const val MAX_FPS = 60
        const val MIN_BITRATE_KBPS = 300

        /** 20000 kbps 是单路上行的现实天花板（桌面 profile 的 max 是 12000）。 */
        const val MAX_BITRATE_KBPS = 20000

        /**
         * 关键帧间隔固定 2 秒。
         *
         * 为什么不是桌面 office profile 的 60 帧：帧率会被降到 15/10（弱网），60 帧在 10 fps
         * 下就是 6 秒一个 IDR——丢一个关键帧，对端要黑 6 秒。按秒而不是按帧定，降帧率时
         * 「最坏恢复时间」保持不变。为什么不是更短：每多一个 IDR 就多一帧几倍大的数据，
         * 弱链路上它自己就是堵塞源。
         */
        const val KEYFRAME_INTERVAL_SEC = 2
    }
}

/**
 * 采集尺寸的换算（纯 Kotlin，可 JVM 单测）。
 *
 * 屏幕尺寸与编码尺寸是两件事：VirtualDisplay 按屏幕原尺寸镜像，编码器按这里算出来的尺寸
 * 输出。搞混的后果不是崩溃，而是「横屏的手机被编成一张竖着放的扁图」——主控端看着像比例错了，
 * 实际是采集几何错了。
 */
object ScreenGeometry {
    /**
     * 把屏幕尺寸夹到 [maxLongEdge] 以内，保持宽高比、不放大、宽高取偶数。
     *
     * 为什么按**长边**而不是按宽度：笔记本/桌面是横屏（长边 = 宽），手机是竖屏（长边 = 高）。
     * 若一律夹宽度，1080×2400 的手机会被 “1920 宽” 放大成 1920×4266 —— 像素数是原生的 3 倍，
     * 编码器直接放弃（而失败点看起来像「编码器不支持这个分辨率」）。按长边夹，竖屏得到
     * 864×1920，横屏得到 1920×864，两种朝向的编码开销一样。
     *
     * 取偶数是编码器的输入约束（4:2:0 色度的色度块 2×2），奇数宽高会被实现方偷偷补齐成
     * 多一行的缓冲，于是「编码尺寸」与「主控端算出来的落点比例」差一丝。
     */
    fun captureSize(source: VideoSize, maxLongEdge: Int): VideoSize {
        if (source.width < 2 || source.height < 2) return VideoSize(0, 0)
        val longEdge = maxOf(source.width, source.height)
        val scale = if (maxLongEdge in 1 until longEdge) maxLongEdge.toDouble() / longEdge else 1.0
        return VideoSize(evenAtMost(source.width * scale), evenAtMost(source.height * scale))
    }

    /** 向下取偶；不足 2 时返回 2（编码器不接受 0/1）。 */
    private fun evenAtMost(value: Double): Int {
        val floored = value.toInt()
        return (floored - floored % 2).coerceAtLeast(2)
    }
}
