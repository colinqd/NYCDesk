package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 音频采集口径的单测：码率夹取与 PCM 时间戳。
 *
 * 两件事都和三端一致性有关：
 *   * [AudioSpec.clampKbps] 与原生 `audio.hpp::ClampAudioKbps` 必须给出同一个答案——
 *     同一份请求在两端口径不同，`audio_state` 里回报的码率就对不上；
 *   * 时间戳按**累计采样数**算（`audio_timing.hpp`），不是「块序号 × 块时长」。
 *     44100/480 除不尽，逐块累加的误差在第 1000 块会跑到上百毫秒，表现是声音越来越落后于画面。
 */
class AudioSpecTest {

    @Test
    fun wireFormatMatchesDesktopContract() {
        assertEquals(48000, AudioSpec.SAMPLE_RATE)
        assertEquals(1, AudioSpec.CHANNELS)
        assertEquals(10, AudioSpec.BLOCK_MS)
        assertEquals(480, AudioSpec.BLOCK_FRAMES)
        assertEquals(3, AudioSpec.STREAM_ID)
    }

    @Test
    fun bitrateClampMatchesNativeRule() {
        // 0 = 没指定 → 128；<64 语音糊；>192 感知收益很小还会跟视频抢通道。
        assertEquals(128, AudioSpec.clampKbps(0))
        assertEquals(128, AudioSpec.clampKbps(-1))
        assertEquals(96, AudioSpec.clampKbps(20))
        assertEquals(96, AudioSpec.clampKbps(64))
        assertEquals(96, AudioSpec.clampKbps(96))
        assertEquals(128, AudioSpec.clampKbps(128))
        assertEquals(192, AudioSpec.clampKbps(192))
        assertEquals(192, AudioSpec.clampKbps(500))
    }

    @Test
    fun blocksAt48kAreExactlyTenMilliseconds() {
        val clock = AudioBlockClock()
        assertEquals(10, clock.nominalBlockMs)
        assertEquals(0, clock.msForSamples(0))
        assertEquals(10, clock.durationMsFor(0, 480))
        assertEquals(10, clock.durationMsFor(480, 480))
        // 第 100 块的起点 = 一秒钟（48000 采样）。
        assertEquals(1000, clock.msForSamples(100L * 480))
    }

    @Test
    fun oddRatesNeverDrift() {
        // 44.1 kHz + 1024 帧一块：单块时长在 23/24 ms 之间跳，但累计时间点必须严格等于
        // round(samples * 1000 / 44100)，误差不许累积。
        val clock = AudioBlockClock(sampleRate = 44100)
        var samples = 0L
        var summed = 0L
        repeat(100) {
            summed += clock.durationMsFor(samples, 1024)
            samples += 1024
        }
        assertEquals(clock.msForSamples(samples), summed)
        assertEquals(2322, summed)
    }

    @Test
    fun shortReadIsChargedByActualFrames() {
        // 设备给不满一块时按实际帧数算时长，不假装是整块（假装的话音频时间轴会被拉长）。
        // 半块（240 帧）是 5 ms；紧接着再读满一块（480 帧）仍然是 10 ms。
        val clock = AudioBlockClock()
        assertEquals(5, clock.durationMsFor(0, 240))
        assertEquals(10, clock.durationMsFor(240, 480))
        // 累计时间点仍然严格按采样数算：240 帧 = 5 ms，720 帧 = 15 ms。
        assertEquals(5, clock.msForSamples(240))
        assertEquals(15, clock.msForSamples(720))
    }

    @Test
    fun pcmBlockCarriesFramesNotBytes() {
        // frames 写成字节数会让下一层算时长时差一倍（480 帧 = 960 字节）。
        val block = AudioPcmBlock(ByteArray(960), frames = 480, startMs = 0, durationMs = 10)
        assertEquals(480, block.frames)
        assertEquals(MediaStreams.AUDIO, block.streamId)
        assertEquals(48000, block.sampleRate)
    }
}
