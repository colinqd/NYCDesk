package com.nycdesk.app.media

import android.media.MediaCodecInfo
import android.media.MediaFormat

/**
 * 一路 `video/avc` 编码器的完整参数（纯 Kotlin，可 JVM 单测）。
 *
 * 为什么把参数从 MediaCodec 里抽出来：`./gradlew :app:testDebugUnitTest` 跑在 JVM 上，
 * `MediaCodec`/`MediaFormat` 的方法一律返回默认值（`unitTests.isReturnDefaultValues = true`），
 * 拿它们做断言等于断言「桩函数返回了 0」。所以「宽/高/帧率/码率 → MediaFormat 字段」这条映射
 * 必须落在不依赖框架的类上，[mediaFormatFields] 的键就是 `MediaFormat` 的真实键名
 * （值来自 `MediaFormat.KEY_*` 常量，编译期内联），单测逐键断言。
 *
 * 编码口径与桌面宿主对齐（`native/common/include/nycdesk/media/encoder.hpp`）：
 *   * `COLOR_FormatSurface`：屏幕帧由 VirtualDisplay 直接投进编码器，不回拷 YUV
 *     （手机上一次 1080p 的 CPU 回拷就要十几毫秒，30 fps 的预算只有 33 ms）；
 *   * Baseline profile：无 B 帧 ⇒ 每个 IDR 独立可解，且任何年代的对端解码器都吃
 *     （桌面侧 `encoder_openh264.cpp` 选 PRO_BASELINE 是同一个理由）；
 *   * VBR：MediaCodec 没有「峰值受限 VBR」这一档，VBR 是唯一同时表达「目标码率」与
 *     「画面突变时临时超一点」的模式。
 */
data class VideoFormatSpec(
    val width: Int,
    val height: Int,
    val fps: Int,
    val bitrateBps: Int,
    val keyframeIntervalSec: Int = VideoQuality.KEYFRAME_INTERVAL_SEC,
    val mime: String = MediaFormat.MIMETYPE_VIDEO_AVC,
    val colorFormat: Int = MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface,
    val bitrateMode: Int = MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR,
    val profile: Int = MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline,
) {
    /** 这次编码的全部输出尺寸（主控端按它算落点，编码器按它分配缓冲，两边必须同源）。 */
    val size: VideoSize get() = VideoSize(width, height)

    /** 关键帧间隔（帧数）。MediaFormat 收的是**秒**，帧数只在日志/对账时用得上。 */
    val keyframeIntervalFrames: Int get() = keyframeIntervalSec * fps

    /** `MediaFormat` 的键 → 值。顺序固定，日志里两条 spec 的 diff 才读得出来。 */
    fun mediaFormatFields(): Map<String, Any> = linkedMapOf(
        MediaFormat.KEY_MIME to mime,
        MediaFormat.KEY_WIDTH to width,
        MediaFormat.KEY_HEIGHT to height,
        MediaFormat.KEY_COLOR_FORMAT to colorFormat,
        MediaFormat.KEY_BIT_RATE to bitrateBps,
        MediaFormat.KEY_FRAME_RATE to fps,
        MediaFormat.KEY_I_FRAME_INTERVAL to keyframeIntervalSec,
        MediaFormat.KEY_BITRATE_MODE to bitrateMode,
        MediaFormat.KEY_PROFILE to profile,
        // 不传 KEY_PREPEND_HEADER_TO_SYNC_FRAMES：它只是「提示」，但 c2.android.avc.encoder
        // 在 configure 阶段就把它判成 BAD_VALUE（模拟机实测，2026-12-09），整条采集起不来。
        // 参数集由 AnnexB.ensureParameterSets 在每帧上补齐，不依赖这个键。
    )
}

object VideoFormatSpecs {
    /**
     * 采集尺寸 + 目标参数 → 编码器参数。
     *
     * 宽高在这里再取一次偶数：调用方（旋转/分辨率变化那条路）拿到的是系统报的屏幕尺寸，
     * 它不保证偶数（有设备报 1081 之类）。夹在**这一个**函数里，编码器实现就不用
     * 各自再防一遍——两处各防一次的结果是其中一处会忘。
     */
    fun forQuality(size: VideoSize, quality: VideoQuality): VideoFormatSpec {
        val q = quality.sanitized()
        return VideoFormatSpec(
            width = evenAtLeast2(size.width),
            height = evenAtLeast2(size.height),
            fps = q.fps,
            bitrateBps = q.bitrateKbps * 1000,
            keyframeIntervalSec = VideoQuality.KEYFRAME_INTERVAL_SEC,
        )
    }

    private fun evenAtLeast2(value: Int): Int {
        if (value < 2) return 2
        return value - value % 2
    }
}
