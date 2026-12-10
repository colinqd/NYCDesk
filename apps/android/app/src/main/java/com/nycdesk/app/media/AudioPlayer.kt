package com.nycdesk.app.media

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaFormat
import android.os.SystemClock
import android.util.Log
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.log10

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
    data class Packet(
        val seq: Long,
        val aac: ByteArray,
        val durationMs: Int,
        // 到达本机的单调时刻（SystemClock.elapsedRealtime）。延迟分段的起点就是它：
        // 没有它，本端能算的只有"解码之后到播出"，而那段恰好是最不容易出问题的一段。
        val arrivedMs: Long = 0L,
    )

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
        // 最近一帧的五段延迟；null = 还没有可算的帧（刚起播/全在补静音）。
        val latency: AudioLatency.Segments? = null,
        // 音量键放大之前的电平：分清「源就小」与「混音后音量小」只能靠它。
        val peakDbfs: Double = SILENT_DBFS,
        val latencyP50Ms: Int = 0,
        val latencyP95Ms: Int = 0,
    )

    @Volatile
    var stats: Stats = Stats(0, 0, 0, 0, 0, 0, 0, false)
        private set

    /**
     * 本端测到的路径往返时延（ms）。0 = 未测量（直连路径在会话层没有测量点）。
     *
     * 必须由外面注入而不是在这里编一个：延迟分段里的"网络"一栏只能是测量值，
     * 编出来的数会让整行 `e2e≈` 变成一个既不能复现也不能反驳的结论。
     */
    @Volatile
    var rttMs: Int = 0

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
        // 到达时刻在这里补：调用方（网络读线程）只需要关心包内容，延迟分段的起点
        // 由本类负责。已经带时刻的包原样保留（重放/测试可以自己给时间轴）。
        val stamped = if (packet.arrivedMs > 0L) {
            packet
        } else {
            packet.copy(arrivedMs = SystemClock.elapsedRealtime())
        }
        synchronized(queueLock) {
            if (queue.size >= 200) {
                queue.removeFirst()
            }
            queue.addLast(stamped)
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
                // 只要设备的最小缓冲（模拟机 8720 B ≈ 90 ms，原来写死 250 ms）：COL-230 实测它是
                // 整条链路 p50 的 238/358 ms，而 MODE_STREAM 的写调用本就按硬件节拍返回。
                .setBufferSizeInBytes(maxOf(minBuffer, sampleRate * channels * 2 * 21 / 1000))
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
        } catch (error: Exception) {
            lastError = error.message ?: error.javaClass.simpleName
            codec.stop()
            codec.release()
            return
        }
        // 音量键只作用在媒体流上：volumeControlStream 不是 STREAM_MUSIC(3) 时键永远够不到这段声音。
        Log.i(TAG, "audio_route stream=" + track.audioAttributes.volumeControlStream + " usage=" +
            track.audioAttributes.usage + " buffer_bytes=" + track.bufferSizeInFrames * channels * 2 +
            " min_buffer=" + minBuffer + " rate=" + sampleRate + " ch=" + channels)
        try {
            track.play()
            val info = MediaCodec.BufferInfo()
            val pendingSeqs = ArrayDeque<Long>()
            // seq → 这一帧的三段本地时刻。只在播放线程里读写；条数按在途帧数有界
            // （解码器输出与抖动缓冲各留几帧），超出就丢最旧的，绝不无界增长。
            val traces = HashMap<Long, AudioLatency.Trace>()
            var lastSeq = -1L
            var packetsReceived = 0L
            var framesPlayed = 0L
            var writtenFrames = 0L
            var lastLatency: AudioLatency.Segments? = null
            // 取走所有已解出的帧。局部函数而不是内联：喂输入那一段在「拿不到输入缓冲」时
            // 也要调它（那是唯一的解锁路径），内联就会出现两份同样的代码。
            fun drainOutputs() {
                var outIndex = codec.dequeueOutputBuffer(info, 0)
                while (outIndex >= 0) {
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
                        val decodedAtMs = SystemClock.elapsedRealtime()
                        traces[seq] = traces[seq]?.copy(decodedMs = decodedAtMs)
                            ?: AudioLatency.Trace(0L, 0L, decodedAtMs)
                        jitter.push(
                            AudioJitterBuffer.Frame(seq, pcm, durationMs),
                            SystemClock.elapsedRealtime(),
                        )
                    }
                    codec.releaseOutputBuffer(outIndex, false)
                    outIndex = codec.dequeueOutputBuffer(info, 0)
                }
            }
            // 一秒一格的读数：峰值（音量键放大之前的电平）与延迟分位数（p95 才是「卡」的那段）。
            val latencyWindow = LatencyWindow()
            var windowPeakDbfs = SILENT_DBFS
            var windowStartMs = SystemClock.elapsedRealtime()

            while (running) {
                var idle = true
                // 1) 喂入站包：**一轮把能喂的都喂掉**。
                //
                // 原来一轮只喂一个包，其余的留在内部队列里等下一轮 —— 实测「到达 → 交给解码器」
                // 这一段占了 117 ms，而一帧只有 21 ms。一轮喂多条之后这段只剩一两帧的量。
                var fed = 0
                while (fed < MAX_FEED_PER_TURN) {
                    val next = synchronized(queueLock) { queue.removeFirstOrNull() } ?: break
                    // 先非阻塞要输入缓冲：要不到说明解码器还攥着输入等输出，而唯一解法是现在取走输出，
                    // 原来阻塞等 2 s 会让两端互相等（最坏整段静音）。
                    var index = codec.dequeueInputBuffer(0)
                    if (index < 0) { drainOutputs(); index = codec.dequeueInputBuffer(INPUT_WAIT_US) }
                    if (index < 0) {
                        synchronized(queueLock) { queue.addFirst(next) }  // 拿不到就按原序放回，下一轮再来
                        break
                    }
                    val buffer = codec.getInputBuffer(index) ?: ByteBuffer.allocate(0)
                    buffer.clear()
                    buffer.put(next.aac)
                    codec.queueInputBuffer(index, 0, next.aac.size, 0, 0)
                    pendingSeqs.addLast(next.seq)
                    lastSeq = next.seq
                    ++packetsReceived
                    if (traces.size >= 64) {
                        traces.remove(traces.keys.first())
                    }
                    traces[next.seq] = AudioLatency.Trace(
                        arrivedMs = next.arrivedMs,
                        decodeStartMs = SystemClock.elapsedRealtime(),
                    )
                    idle = false
                    ++fed
                }
                // 2) 取解码结果，交给抖动缓冲。
                drainOutputs()
                // 3) 到点就播（写调用自己按播放速度返回）。
                val due = jitter.poll(SystemClock.elapsedRealtime())
                if (due != null) {
                    val writeStartMs = SystemClock.elapsedRealtime()
                    track.write(due, 0, due.size)
                    ++framesPlayed
                    idle = false
                    // 设备缓冲里还没播出去的时长：AudioTrack 的播放头与"已写入帧数"的差。
                    // 这一段是用户最容易忽略、却经常是最大的一块（设备缓冲按硬件周期走）。
                    writtenFrames += (due.size / channels).toLong()
                    val head = try {
                        track.playbackHeadPosition.toLong()
                    } catch (_: Exception) {
                        0L
                    }
                    val playoutMs = if (writtenFrames > head) {
                        (((writtenFrames - head) * 1000L) / sampleRate).toInt()
                    } else {
                        0
                    }
                    // 序号从抖动缓冲要：交出来的若是补的静音，它是 -1（那样就没有可算的分段，
                    // 而不是把延迟错记到上一帧头上）。
                    // 峰值取这一帧真正写下去的数据，补的静音也算 —— 用户听到的正是它。
                    val framePeak = pcmPeakDbfs(due)
                    if (framePeak > windowPeakDbfs) windowPeakDbfs = framePeak
                    val trace = jitter.lastPolledSeq.takeIf { it >= 0L }?.let { traces.remove(it) }
                    if (trace != null) {
                        lastLatency = AudioLatency.segments(
                            trace = trace,
                            playedMs = writeStartMs,
                            playoutMs = playoutMs,
                            rttMs = rttMs,
                        )
                        latencyWindow.add(lastLatency.endToEndMs)
                    }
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
                    latency = lastLatency,
                    peakDbfs = windowPeakDbfs,
                    latencyP50Ms = latencyWindow.p50,
                    latencyP95Ms = latencyWindow.p95,
                )
                if (SystemClock.elapsedRealtime() - windowStartMs >= 1000L) {
                    windowStartMs = SystemClock.elapsedRealtime(); windowPeakDbfs = SILENT_DBFS
                }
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

        private const val TAG = "NycDeskAudio"
        // 一轮最多喂几帧：够清积压，又不会在异常数据上转圈。拿不到输入缓冲时最多等这么久（微秒）。
        private const val MAX_FEED_PER_TURN = 4
        private const val INPUT_WAIT_US = 5_000L
    }
}

// 电平必须是**能被音量键放大之前**的量：只有把「源就小」与「混音后音量小」分开，才知道修哪一端。
internal const val SILENT_DBFS = -120.0

/** 一块交错 PCM 的峰值 dBFS；全零回地板而不是 0（0 dBFS 是「最响」，报成静音会读反）。 */
internal fun pcmPeakDbfs(samples: ShortArray): Double {
    var peak = 0
    for (value in samples) peak = maxOf(peak, abs(value.toInt()))
    return if (peak == 0) SILENT_DBFS else maxOf(20.0 * log10(peak / 32767.0), SILENT_DBFS)
}
