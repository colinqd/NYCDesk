package com.nycdesk.app.media

import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder

/**
 * 麦克风采集（`AudioRecord` → 48 kHz/16 bit/单声道 PCM，10 ms 一块）。
 *
 * **本版未交付**：被控端麦克风链路没有接进生产路径——[AndroidFrameSource.updateGrants] 没有
 * 调用方、`audioSink` 没有赋值，所以这里只有单测在驱动；能力位 `AUDIO_SUPPORTED=false` 如实上报。
 * 保留实现是给后续接 AAC 编码与授权 UI 用的，不要因为「代码在」就当成已交付。
 *
 * 这一层**不判定授权**：能不能开由会话层持有的 [MediaGrants] 决定，调用方
 * （[AndroidFrameSource]）只在授权为真时调用 [start]。为什么这么切：把判定放在这里
 * 意味着每个调用点都要再判一次，而「某个调用点忘了判」正是隐私类缺陷的经典形状。
 *
 * 停必须**立刻**：`stop()` 同步 join 采集线程并释放 AudioRecord（系统录音指示器随之灭）。
 * 只置标志位不释放的话，麦克风会一直被占着——用户看到的是「关了开关指示器还亮」。
 *
 * 失败经 [onError] 上报，绝不静默：`AudioRecord` 拿不到设备/缺权限时给出的是一串负数，
 * 而「没有数据」和「麦克风坏了」在用户那里的处置完全不同。
 */
class AudioCapture(
    private val onBlock: (AudioPcmBlock) -> Unit,
    private val onError: (String) -> Unit,
) {
    private var record: AudioRecord? = null
    private var thread: Thread? = null

    @Volatile
    private var running = false

    private val clock = AudioBlockClock()

    val isRunning: Boolean get() = running

    fun start(): Boolean {
        if (running) return true
        val minBuffer = AudioRecord.getMinBufferSize(
            AudioSpec.SAMPLE_RATE,
            AudioFormat.CHANNEL_IN_MONO,
            AudioFormat.ENCODING_PCM_16BIT,
        )
        if (minBuffer <= 0) {
            onError("麦克风不支持 48 kHz/16 bit/单声道（getMinBufferSize=$minBuffer）")
            return false
        }
        val bufferBytes = maxOf(minBuffer, AudioSpec.BLOCK_FRAMES * AudioSpec.BYTES_PER_FRAME * 4)
        val created = try {
            AudioRecord.Builder()
                .setAudioSource(MediaRecorder.AudioSource.MIC)
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(AudioSpec.SAMPLE_RATE)
                        .setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                        .build(),
                )
                .setBufferSizeInBytes(bufferBytes)
                .build()
        } catch (t: Throwable) {
            onError("打开麦克风失败：${t.message ?: t.javaClass.simpleName}")
            return false
        }
        if (created.state != AudioRecord.STATE_INITIALIZED) {
            runCatching { created.release() }
            onError("麦克风未就绪（可能被其它应用占用，或未授予录音权限）")
            return false
        }
        try {
            created.startRecording()
        } catch (t: Throwable) {
            runCatching { created.release() }
            // SecurityException 在这里最常见：会话宿主没拿到 RECORD_AUDIO 运行时权限。
            onError("开始录音失败：${t.message ?: t.javaClass.simpleName}")
            return false
        }
        if (created.recordingState != AudioRecord.RECORDSTATE_RECORDING) {
            runCatching { created.release() }
            onError("麦克风没有进入录音状态（可能被系统静音策略拒绝）")
            return false
        }
        record = created
        running = true
        thread = Thread(::loop, "nycd-audio-record").apply {
            isDaemon = true
            start()
        }
        return true
    }

    fun stop() {
        if (!running && record == null) return
        running = false
        val closing = record
        record = null
        val worker = thread
        thread = null
        // 采集线程阻塞在 read 上，最多阻塞一块（10~20 ms）；等到它退出再释放设备，
        // 避免 release 与 read 并发（后者会拿到 ERROR_INVALID_OPERATION）。
        if (worker != null && worker !== Thread.currentThread()) worker.join(STOP_JOIN_MS)
        runCatching { closing?.stop() }
        runCatching { closing?.release() }
    }

    private fun loop() {
        val recorder = record ?: return
        val chunk = ShortArray(AudioSpec.BLOCK_FRAMES)
        var emittedFrames = 0L
        while (running) {
            val read = try {
                recorder.read(chunk, 0, chunk.size)
            } catch (t: Throwable) {
                if (running) onError("读麦克风失败：${t.message ?: t.javaClass.simpleName}")
                return
            }
            if (read <= 0) {
                if (read < 0 && running) onError("读麦克风返回错误码 $read")
                continue
            }
            val bytes = ByteArray(read * AudioSpec.BYTES_PER_FRAME)
            for (index in 0 until read) {
                val sample = chunk[index].toInt()
                bytes[index * 2] = (sample and 0xFF).toByte()
                bytes[index * 2 + 1] = ((sample shr 8) and 0xFF).toByte()
            }
            val startMs = clock.msForSamples(emittedFrames)
            val durationMs = clock.durationMsFor(emittedFrames, read)
            emittedFrames += read
            onBlock(AudioPcmBlock(bytes, read, startMs, durationMs))
        }
    }

    private companion object {
        const val STOP_JOIN_MS = 500L
    }
}
