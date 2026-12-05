package com.nycdesk.app.media

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaFormat
import android.os.SystemClock
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 远端麦克风的播放端（NYCD-154）：MediaCodec 解 AAC-LC → [AudioJitterBuffer] → AudioTrack。
 *
 * 分工与可测性：**所有判据都在可 JVM 单测的两处** —— 帧的时长/序号在
 * [com.nycdesk.app.protocol.AudioMsg]，抖动/补齐/丢旧在 [AudioJitterBuffer]。
 * 本类只做三件 OS 调用：建解码器、解码、写 AudioTrack。它不在这里做第二个判据副本，
 * 因为那副本只能在真机上验证（CREW：没在真机上点过的结论不许写成"已验证"）。
 *
 * 为什么解码与播放放在同一个线程：解码器输出的 PCM 顺序就是播放顺序，两个线程之间
 * 只需要一条队列、却多两处竞态（输出缓冲被谁归还、AudioTrack 被谁释放）。音频线程
 * 每轮做很小的活（一次 dequeue + 一次 write），一个线程足够。
 *
 * 为什么 AudioTrack 用 MODE_STREAM 阻塞写：写调用本身按播放速度返回，于是"节拍"由
 * 硬件时钟决定 —— 用 `Thread.sleep` 排程会在系统负载下漂，越听越滞后。
 *
 * 线程安全：`push` 可以从网络读线程调用（只投递到内部队列）；`stop` 可从主线程调用。
 */
class AudioPlayer {

    /** 一帧入站 AAC（raw，无 ADTS 头）及其序号与名义时长。 */
    data class Packet(val seq: Long, val aac: ByteArray, val durationMs: Int)

    /** 读数（主控端「详情」与底栏标签读它；语义见各自字段）。 */
    data class Stats(
        val jitterMs: Int,
        val packetsReceived: Long,
        val framesPlayed: Long,
        val silenceFrames: Long,
        val gapsSkipped: Long,
        val lateDropped: Long,
        val overflowDropped: Long,
        val playing: Boolean,
    )

    @Volatile
    var stats: Stats = Stats(0, 0, 0, 0, 0, 0, 0, false)
        private set

    private val queue = ArrayDeque<Packet>()
    private val queueLock = Any()
    private var thread: Thread? = null

    @Volatile
    private var running = false

    /**
     * 开始播放。必须在**拿到 ASC 之后**调用（`audio_state` 的 `asc` 字段）——
     * 没有它 MediaCodec 建不起来，猜一个配置只会解出噪声。
     */
    @Synchronized
    fun start(asc: ByteArray, sampleRate: Int, channels: Int) {
        stop()
        if (asc.isEmpty() || sampleRate <= 0 || channels <= 0) {
            return
        }
        synchronized(queueLock) { queue.clear() }
        running = true
        thread = Thread({ runLoop(asc, sampleRate, channels) }, "nycdesk-audio").apply {
            isDaemon = true
            start()
        }
    }

    /** 停播并释放设备（关开关 / 断会话 / 错误态都要走它，不能只置位标志）。 */
    @Synchronized
    fun stop() {
        running = false
        thread?.join(500)
        thread = null
        synchronized(queueLock) { queue.clear() }
    }

    /** 投递一帧。队列上限 200 帧（≈4 秒）：超了就丢最旧的，宁可丢音频也不让内存无界。 */
    fun push(packet: Packet) {
        synchronized(queueLock) {
            if (queue.size >= 200) {
                queue.removeFirst()
            }
            queue.addLast(packet)
        }
    }

    private fun runLoop(asc: ByteArray, sampleRate: Int, channels: Int) {
        val jitter = AudioJitterBuffer()
        val format = MediaFormat.createAudioFormat(MIME_AAC, sampleRate, channels).apply {
            setByteBuffer("csd-0", ByteBuffer.wrap(asc))
            setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 4096)
        }
        // 解码器与播放设备都是"建不起来就是没有"的资源：失败时把原因留给 UI 显示，
        // 不在这里退化成"静默不出声"（那正是用户最难判断的一种失败）。
        val codec = try {
            MediaCodec.createDecoderByType(MIME_AAC).also {
                it.configure(format, null, null, 0)
                it.start()
            }
        } catch (error: Exception) {
            lastError = error.message ?: error.javaClass.simpleName
            return
        }
        val minBuffer = AudioTrack.getMinBufferSize(
            sampleRate,
            if (channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO,
            AudioFormat.ENCODING_PCM_16BIT,
        )
        val track = try {
            AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                        .build(),
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(sampleRate)
                        .setChannelMask(
                            if (channels == 1) AudioFormat.CHANNEL_OUT_MONO
                            else AudioFormat.CHANNEL_OUT_STEREO,
                        )
                        .build(),
                )
                // 约 250 ms 的硬件缓冲：比抖动上限（120 ms）大，写调用才不会卡住解码。
                .setBufferSizeInBytes(maxOf(minBuffer, sampleRate * channels * 2 / 4))
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
        } catch (error: Exception) {
            lastError = error.message ?: error.javaClass.simpleName
            codec.stop()
            codec.release()
            return
        }
        try {
            track.play()
            val info = MediaCodec.BufferInfo()
            val pendingSeqs = ArrayDeque<Long>()
            var lastSeq = -1L
            var packetsReceived = 0L
            var framesPlayed = 0L

            while (running) {
                var idle = true
                // 1) 喂入站包。
                val next = synchronized(queueLock) { queue.removeFirstOrNull() }
                if (next != null) {
                    val index = codec.dequeueInputBuffer(2_000)
                    if (index >= 0) {
                        val buffer = codec.getInputBuffer(index) ?: ByteBuffer.allocate(0)
                        buffer.clear()
                        buffer.put(next.aac)
                        codec.queueInputBuffer(index, 0, next.aac.size, 0, 0)
                        pendingSeqs.addLast(next.seq)
                        lastSeq = next.seq
                        ++packetsReceived
                        idle = false
                    } else {
                        // 输入缓冲暂时没有：把包放回去（顺序不能乱）。
                        synchronized(queueLock) { queue.addFirst(next) }
                    }
                }
                // 2) 取解码结果，交给抖动缓冲。
                var outIndex = codec.dequeueOutputBuffer(info, 0)
                while (outIndex >= 0) {
                    idle = false
                    val buffer = codec.getOutputBuffer(outIndex)
                    if (buffer != null && info.size > 0) {
                        val pcm = ShortArray(info.size / 2)
                        buffer.position(info.offset)
                        buffer.limit(info.offset + info.size)
                        buffer.order(ByteOrder.nativeOrder()).asShortBuffer().get(pcm)
                        val samples = pcm.size / channels
                        val durationMs = maxOf(1, samples * 1000 / sampleRate)
                        val seq = pendingSeqs.removeFirstOrNull() ?: (lastSeq + 1)
                        if (seq > lastSeq) lastSeq = seq
                        jitter.push(
                            AudioJitterBuffer.Frame(seq, pcm, durationMs),
                            SystemClock.elapsedRealtime(),
                        )
                    }
                    codec.releaseOutputBuffer(outIndex, false)
                    outIndex = codec.dequeueOutputBuffer(info, 0)
                }
                // 3) 到点就播（写调用自己按播放速度返回）。
                val due = jitter.poll(SystemClock.elapsedRealtime())
                if (due != null) {
                    track.write(due, 0, due.size)
                    ++framesPlayed
                    idle = false
                }
                stats = Stats(
                    jitterMs = jitter.jitterMs,
                    packetsReceived = packetsReceived,
                    framesPlayed = framesPlayed,
                    silenceFrames = jitter.silenceFrames,
                    gapsSkipped = jitter.gapsSkipped,
                    lateDropped = jitter.lateDropped,
                    overflowDropped = jitter.overflowDropped,
                    playing = jitter.playing,
                )
                if (idle) {
                    Thread.sleep(2)
                }
            }
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        } catch (error: Exception) {
            // 解码/播放中途失败：把原因留给上层显示（不在这里退化成"静默不出声"）。
            lastError = error.message ?: error.javaClass.simpleName
        } finally {
            try {
                track.stop()
            } catch (_: Exception) {
            }
            track.release()
            try {
                codec.stop()
            } catch (_: Exception) {
            }
            codec.release()
            stats = stats.copy(playing = false, jitterMs = 0)
        }
    }

    /** 最近一次解码/播放失败的原因（null = 没有）。UI 用它给出可执行文案。 */
    @Volatile
    var lastError: String? = null
        private set

    companion object {
        const val MIME_AAC = "audio/mp4a-latm"

        /** 需求给的抖动区间：目标 60–120 ms。 */
        const val JITTER_MIN_MS = 60
        const val JITTER_MAX_MS = 120
    }
}
