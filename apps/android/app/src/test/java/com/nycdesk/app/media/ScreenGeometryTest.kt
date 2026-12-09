package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * [VideoQuality] 夹取与 [ScreenGeometry] 换算的单测。
 *
 * 「主控端说 1080p，被控端编出一个 1920×4266」这种错不会崩，只会让编码器起不来或
 * 让对端看到一张比例错掉的图 —— 所以这两条规则必须有判据。
 */
class ScreenGeometryTest {

    @Test
    fun portraitPhoneIsCappedByLongEdgeNotWidth() {
        // 1080×2400 竖屏：按「宽 1920」夹会放大成 1920×4266（原生的 3 倍像素），编码器直接放弃。
        val size = ScreenGeometry.captureSize(VideoSize(1080, 2400), VideoQuality.DEFAULT_MAX_WIDTH)
        assertEquals(VideoSize(864, 1920), size)
    }

    @Test
    fun landscapePhoneGetsTheSamePixelBudget() {
        val size = ScreenGeometry.captureSize(VideoSize(2400, 1080), VideoQuality.DEFAULT_MAX_WIDTH)
        assertEquals(VideoSize(1920, 864), size)
    }

    @Test
    fun desktopSizedScreenIsUntouched() {
        assertEquals(
            VideoSize(1920, 1080),
            ScreenGeometry.captureSize(VideoSize(1920, 1080), VideoQuality.DEFAULT_MAX_WIDTH),
        )
    }

    @Test
    fun smallerScreenIsNeverUpscaled() {
        // 放大只会让码率涨、画质不涨：源就 720p 时上限再大也不该放大。
        assertEquals(
            VideoSize(1280, 720),
            ScreenGeometry.captureSize(VideoSize(1280, 720), VideoQuality.DEFAULT_MAX_WIDTH),
        )
    }

    @Test
    fun lowerCapScalesProportionally() {
        assertEquals(
            VideoSize(324, 720),
            ScreenGeometry.captureSize(VideoSize(1080, 2400), 720),
        )
    }

    @Test
    fun oddSizesAreRoundedDownToEven() {
        // 编码器要偶数（4:2:0 的色度块是 2×2）；奇数会被实现方偷偷补齐，于是编码尺寸与落点比例差一丝。
        val size = ScreenGeometry.captureSize(VideoSize(1081, 2401), VideoQuality.DEFAULT_MAX_WIDTH)
        assertEquals(0, size.width % 2)
        assertEquals(0, size.height % 2)
        assertEquals(VideoSize(864, 1920), size)
    }

    @Test
    fun invalidSourceYieldsZeroSize() {
        // 0×0 不是「1×1 的画面」，而是「这轮没有可镜像的显示」：调用方据此报错而不是起编码器。
        assertEquals(VideoSize(0, 0), ScreenGeometry.captureSize(VideoSize(0, 0), 1920))
    }

    @Test
    fun qualityZeroFieldsFallBackToDefaults() {
        // session.config 里 0 = 「这次没带这个字段」，不是「要 0 像素的编码器」。
        assertEquals(VideoQuality(), VideoQuality(0, 0, 0).sanitized())
    }

    @Test
    fun qualityOutOfRangeIsClamped() {
        val clamped = VideoQuality(-5, 200, 999_999).sanitized()
        assertEquals(VideoQuality.DEFAULT_MAX_WIDTH, clamped.maxWidth)
        assertEquals(VideoQuality.MAX_FPS, clamped.fps)
        assertEquals(VideoQuality.MAX_BITRATE_KBPS, clamped.bitrateKbps)

        val floored = VideoQuality(10, 3, 100).sanitized()
        assertEquals(VideoQuality.MIN_MAX_WIDTH, floored.maxWidth)
        assertEquals(VideoQuality.MIN_FPS, floored.fps)
        assertEquals(VideoQuality.MIN_BITRATE_KBPS, floored.bitrateKbps)
    }

    @Test
    fun saneQualityPassesThrough() {
        assertEquals(VideoQuality(1280, 24, 4000), VideoQuality(1280, 24, 4000).sanitized())
    }

    @Test
    fun keyframeIntervalIsTwoSeconds() {
        // 按秒而不是按帧定：弱网降到 10 fps 时最坏恢复时间仍是 2 s（按 60 帧算就会变成 6 s）。
        assertEquals(2, VideoQuality.KEYFRAME_INTERVAL_SEC)
    }
}
