package com.nycdesk.app.media

import android.media.MediaCodec
import android.media.MediaFormat
import android.view.Surface
import java.util.concurrent.LinkedBlockingQueue

/**
 * H.264 解码上屏（Android 侧，纯 MediaCodec，无 JNI/native 库）。
 *
 * 口径见 reports/evidence/g4a/research/media-decision.md §4/§6：
 *   - video/avc，整帧 Annex-B（SPS/PPS 带内）直接 queueInputBuffer；
 *   - PTS = timestamp_ms * 1000（us，对齐 client_runner.cpp:342）；
 *   - configure 直接输出到 Surface（最省路径，不回拷 YUV）；
 *   - 解码在独立后台单线程，不阻塞 UI。
 *
 * 首帧真正 releaseOutputBuffer(idx, true) 后回调 [onFirstFrame]——UI 据此撤掉 PARTIAL 文案；
 * 在此之前 PARTIAL 保持，不伪造成功。任何 MediaCodec 异常经 [onError] 上报。
 */
class VideoDecoder(
    private val surface: Surface,
    private val onFirstFrame: () -> Unit,
    private val onError: (String) -> Unit,
) : AutoCloseable {
    private val queue = LinkedBlockingQueue<VideoFrameAssembler.CompleteFrame>()
    private var codec: MediaCodec? = null
    private var firstFrameDone = false
    private val bufferInfo = MediaCodec.BufferInfo()

    @Volatile
    private var running = false
    private var thread: Thread? = null

    fun start() {
        if (running) return
        running = true
        thread = Thread({ decodeLoop() }, "nycdesk-video-decode").apply {
            isDaemon = true
            start()
        }
    }

    /** 提交一帧完整 Annex-B（由读取线程调用，非阻塞入队）。 */
    fun submit(frame: VideoFrameAssembler.CompleteFrame) {
        if (running) queue.offer(frame)
    }

    private fun decodeLoop() {
        try {
            val c = MediaCodec.createDecoderByType("video/avc")
            val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, 1920, 1080)
            c.configure(format, surface, null, 0)
            c.start()
            codec = c

            while (running || !queue.isEmpty()) {
                val frame = queue.poll(200, java.util.concurrent.TimeUnit.MILLISECONDS) ?: continue

                // 提交输入：整帧 Annex-B；PTS 用 timestamp_ms*1000（us）
                var idx = c.dequeueInputBuffer(INPUT_TIMEOUT_US)
                while (idx < 0 && running) {
                    idx = c.dequeueInputBuffer(INPUT_TIMEOUT_US)
                }
                if (idx < 0) continue
                val buf = c.getInputBuffer(idx) ?: continue
                buf.clear()
                if (frame.annexB.size > buf.capacity()) {
                    // 整帧超过输入 buffer：丢弃并计数（MediaCodec 默认 buffer 通常足够一帧）
                    continue
                }
                buf.put(frame.annexB)
                c.queueInputBuffer(idx, 0, frame.annexB.size, frame.timestampMs * 1000L, 0)

                // 驱动输出：把解码帧渲染到 Surface
                drainOutput(c)
            }
        } catch (e: Throwable) {
            if (running) onError("解码器异常：${e.message ?: e.javaClass.simpleName}")
        } finally {
            releaseCodec()
        }
    }

    /** 输出循环：处理 INFO_OUTPUT_FORMAT_CHANGED / 正常帧 / 错误码。 */
    private fun drainOutput(c: MediaCodec) {
        var outIndex = c.dequeueOutputBuffer(bufferInfo, OUTPUT_TIMEOUT_US)
        var guard = 0
        while (outIndex >= 0 && guard++ < MAX_DRAIN) {
            c.releaseOutputBuffer(outIndex, true) // true = 渲染到 Surface
            if (!firstFrameDone) {
                firstFrameDone = true
                onFirstFrame()
            }
            if (bufferInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
            outIndex = c.dequeueOutputBuffer(bufferInfo, 0)
        }
        if (outIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
            // Surface 模式下格式变化由 codec 自行处理，无需重新 configure。
        } else if (outIndex == MediaCodec.INFO_TRY_AGAIN_LATER) {
            // 本帧无输出，等下一帧驱动。
        } else if (outIndex < MediaCodec.INFO_TRY_AGAIN_LATER) {
            onError("解码输出错误码：$outIndex")
        }
    }

    private fun releaseCodec() {
        try {
            codec?.stop()
            codec?.release()
        } catch (_: Exception) { }
        codec = null
    }

    override fun close() {
        running = false
        queue.clear()
        thread?.interrupt()
        try { thread?.join(500) } catch (_: InterruptedException) { }
        releaseCodec()
    }

    companion object {
        private const val INPUT_TIMEOUT_US = 100_000L    // 100ms
        private const val OUTPUT_TIMEOUT_US = 100_000L
        private const val MAX_DRAIN = 64
    }
}
