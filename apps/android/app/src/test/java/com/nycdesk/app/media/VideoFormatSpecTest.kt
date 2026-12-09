package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Test

/**
 * 「宽/高/帧率/码率 → `MediaFormat` 字段」的单测。
 *
 * 断言用的是 `MediaFormat.KEY_*` 的**真实字符串**（"bit-rate"、"i-frame-interval"…）：
 * JVM 单测里 `MediaFormat` 只有桩，拿 `format.getInteger(key)` 断言等于断言桩函数的返回值。
 * 这里断的是「喂给框架的键值对本身」，而键名就是框架的公开契约。
 */
class VideoFormatSpecTest {

    @Test
    fun mapsWidthHeightFpsAndBitrate() {
        val fields = VideoFormatSpecs.forQuality(
            VideoSize(1920, 1080),
            VideoQuality(maxWidth = 1920, fps = 30, bitrateKbps = 8000),
        ).mediaFormatFields()

        assertEquals("video/avc", fields["mime"])
        assertEquals(1920, fields["width"])
        assertEquals(1080, fields["height"])
        assertEquals(30, fields["frame-rate"])
        // 键名是 MediaFormat.KEY_BIT_RATE = "bitrate"（不是 "bit-rate"）。
        // 值收 bps；kbps 直接塞进去会少三个数量级（画面糊成一片但完全不报错）。
        assertEquals(8_000_000, fields["bitrate"])
    }

    @Test
    fun doesNotPassUnsupportedPrependHint() {
        // 模拟机的 c2.android.avc.encoder 在 configure 阶段把这个「提示」判成 BAD_VALUE，
        // 整条采集起不来（2026-12-09 模拟机复现）。参数集由 AnnexB.ensureParameterSets 保证。
        val fields = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality()).mediaFormatFields()
        assertFalse(fields.containsKey("prepend-sps-pps-to-idr-frames"))
    }

    @Test
    fun keyframeIntervalIsInSeconds() {
        val fields = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(fps = 15)).mediaFormatFields()
        assertEquals(2, fields["i-frame-interval"])
    }

    @Test
    fun surfaceInputAndVariableBitrate() {
        val fields = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality()).mediaFormatFields()
        // COLOR_FormatSurface：屏幕帧由 VirtualDisplay 直接投进编码器，不做 CPU 回拷。
        assertEquals(0x7F000789, fields["color-format"])
        // BITRATE_MODE_VBR = 1（MediaCodec 没有「峰值受限 VBR」这一档）。
        assertEquals(1, fields["bitrate-mode"])
        // Baseline profile：无 B 帧，每个 IDR 独立可解，老对端也吃。
        assertEquals(0x01, fields["profile"])
    }

    @Test
    fun oddCaptureSizeIsEvenedBeforeConfigure() {
        val spec = VideoFormatSpecs.forQuality(VideoSize(1921, 1081), VideoQuality())
        assertEquals(1920, spec.width)
        assertEquals(1080, spec.height)
    }

    @Test
    fun degenerateCaptureSizeBecomesTwoPixelsNotZero() {
        val spec = VideoFormatSpecs.forQuality(VideoSize(0, 1), VideoQuality())
        assertEquals(2, spec.width)
        assertEquals(2, spec.height)
    }

    @Test
    fun keyframeIntervalFramesFollowsFps() {
        assertEquals(60, VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(fps = 30)).keyframeIntervalFrames)
        assertEquals(20, VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(fps = 10)).keyframeIntervalFrames)
    }

    @Test
    fun qualityChangeMakesSpecsUnequal() {
        // 「参数一样就不重建」全靠 spec 的相等性；码率变了必须不相等，否则降规格会静默失效。
        val base = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 30, 4000))
        assertNotEquals(base, VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 30, 2000)))
        assertNotEquals(base, VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 15, 4000)))
        assertNotEquals(base, VideoFormatSpecs.forQuality(VideoSize(960, 540), VideoQuality(960, 30, 4000)))
        assertEquals(base, VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 30, 4000)))
    }

    @Test
    fun unsanitizedQualityIsClampedOnTheWayIn() {
        // updateQuality 是协议入口：0 与超大值都必须在这里被夹住。
        val spec = VideoFormatSpecs.forQuality(VideoSize(800, 600), VideoQuality(0, 0, 0))
        assertEquals(VideoQuality.DEFAULT_FPS, spec.fps)
        assertEquals(VideoQuality.DEFAULT_BITRATE_KBPS * 1000, spec.bitrateBps)
    }
}
