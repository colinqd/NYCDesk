package com.nycdesk.app.media

/**
 * 麦克风这一路的采集口径（与 `native/common/include/nycdesk/media/audio.hpp` 逐条相同）。
 *
 * 固定 48 kHz / 16 bit / 单声道、10 ms 一块：这三个数是**产品约定**而不是设备能力。
 * 让每个设备按自己的混音格式出数据，等于让上层为 44.1k/立体声/浮点各写一条转换；
 * 而「一块 10 ms」是端到端延迟的下限（再大延迟跟着变大，再小系统调用占比变高、抖动被放大）。
 * Android 侧 `AudioRecord` 会自己把设备格式转成这里要的格式，平台层不做重采样。
 */
object AudioSpec {
    const val SAMPLE_RATE = 48000
    const val CHANNELS = 1
    const val BLOCK_MS = 10
    const val BLOCK_FRAMES = SAMPLE_RATE * BLOCK_MS / 1000

    /** 每采样帧字节数（16 bit 单声道）。 */
    const val BYTES_PER_FRAME = 2

    const val STREAM_ID = MediaStreams.AUDIO

    const val DEFAULT_KBPS = 128
    const val MIN_KBPS = 96
    const val MAX_KBPS = 192

    /**
     * 码率夹取。规则只此一份，三端必须给出同一个答案（原生 `ClampAudioKbps`）：
     * `0` 表示「没指定」→ 默认 128（2026-12-15 第二次调整：立体声 48 kHz 下 128 kbps
     * 才保得住低频；单声道下混会把反相低音抵消，用户实测「男声低音稍差」）；低于 64
     * 语音开始糊；高于 192 感知收益很小，却会和视频抢同一条通道。
     */
    fun clampKbps(kbps: Int): Int = when {
        kbps <= 0 -> DEFAULT_KBPS
        kbps < MIN_KBPS -> MIN_KBPS
        kbps > MAX_KBPS -> MAX_KBPS
        else -> kbps
    }
}

/**
 * PCM 块的时间戳换算（纯 Kotlin，可 JVM 单测）。
 *
 * 与原生 `audio_timing.hpp` 同一条公式：第 n 块的时间点由**累计采样数**算
 * （`round(samples * 1000 / sampleRate)`），不是「块序号 × 块时长」。
 * 为什么必须这样：44100/480 除不尽，逐块累加会让误差在第 1000 块就跑到上百毫秒，
 * 表现是音频越来越落后于画面；而按累计采样数取整，误差永远不超过半毫秒且不会累积。
 */
class AudioBlockClock(val sampleRate: Int = AudioSpec.SAMPLE_RATE) {
    init {
        require(sampleRate > 0) { "采样率必须为正：$sampleRate" }
    }

    /** 从开始采集算起，累计 [samples] 个采样帧对应的时间（毫秒，四舍五入）。 */
    fun msForSamples(samples: Long): Long =
        if (samples <= 0) 0 else (samples * 1000L + sampleRate / 2) / sampleRate

    /** 一块的时长（毫秒）。短读（设备给不满一块）时按实际帧数算，不假装是整块。 */
    fun durationMsFor(startSamples: Long, frames: Int): Int =
        (msForSamples(startSamples + frames) - msForSamples(startSamples)).toInt()

    /** 满块时长：48 kHz/480 帧下恒为 10 ms。 */
    val nominalBlockMs: Int get() = durationMsFor(0, AudioSpec.BLOCK_FRAMES)
}

/**
 * 一块 PCM（小端 int16 交错，单声道下一个采样帧就是两个字节）。
 *
 * [frames] 是**采样帧数**，不是字节数——与原生 `PcmBlock::frames` 同一口径。
 * 写成字节数会让「10 ms 一块」在 48 kHz 下变成 960，而下一层按帧数算时长时会相差一倍。
 */
data class AudioPcmBlock(
    val data: ByteArray,
    val frames: Int,
    val startMs: Long,
    val durationMs: Int,
    val streamId: Int = AudioSpec.STREAM_ID,
    val sampleRate: Int = AudioSpec.SAMPLE_RATE,
)
