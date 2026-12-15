package com.nycdesk.app.media

import android.content.ContentValues
import android.content.Context
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaMuxer
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import android.os.ParcelFileDescriptor
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Records only the remote camera H.264 lane (no desktop pixels, controls or microphone).
 * MediaMuxer I/O is isolated from the session reader by a bounded queue.
 */
@Suppress("TooGenericExceptionCaught") // MediaMuxer/MediaStore 失败时必须统一回收 FD、muxer 与 pending 文件。
class CameraMp4Recorder(
    context: Context,
    width: Int,
    height: Int,
    sets: ParameterSetCache.Sets,
    private val onFinished: (Uri?, String?) -> Unit,
) {
    private data class Sample(val bytes: ByteArray, val ptsUs: Long, val keyframe: Boolean)
    private val app = context.applicationContext
    private val resolver = app.contentResolver
    private val queue = ArrayBlockingQueue<Sample>(90)
    private val uri: Uri
    private val file: File?
    private val descriptor: ParcelFileDescriptor?
    private val muxer: MediaMuxer
    private val track: Int
    @Volatile private var accepting = true
    @Volatile private var failure: String? = null
    private var lastPtsUs = -1L
    private var sawKeyframe = false
    private val worker: Thread

    init {
        require(width > 0 && height > 0) { "摄像头画面尺寸无效" }
        val displayName = "NYCDesk-camera-${System.currentTimeMillis()}.mp4"
        if (Build.VERSION.SDK_INT >= 29) {
            val values = ContentValues().apply {
                put(MediaStore.Video.Media.DISPLAY_NAME, displayName)
                put(MediaStore.Video.Media.MIME_TYPE, "video/mp4")
                put(MediaStore.Video.Media.RELATIVE_PATH, Environment.DIRECTORY_MOVIES + "/NYCDesk")
                put(MediaStore.Video.Media.IS_PENDING, 1)
            }
            uri = resolver.insert(MediaStore.Video.Media.EXTERNAL_CONTENT_URI, values)
                ?: throw IllegalStateException("无法创建录像文件")
            file = null
            val opened = resolver.openFileDescriptor(uri, "w")
            if (opened == null) {
                resolver.delete(uri, null, null)
                throw IllegalStateException("无法打开录像文件")
            }
            descriptor = opened
            muxer = try {
                MediaMuxer(descriptor.fileDescriptor, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
            } catch (error: Throwable) {
                descriptor.close()
                resolver.delete(uri, null, null)
                throw error
            }
        } else {
            val directory = File(app.getExternalFilesDir(Environment.DIRECTORY_MOVIES) ?: app.filesDir, "NYCDesk")
            check(directory.exists() || directory.mkdirs()) { "无法创建录像目录" }
            file = File(directory, displayName)
            uri = Uri.fromFile(file)
            descriptor = null
            muxer = MediaMuxer(file.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
        }
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
            setByteBuffer("csd-0", ByteBuffer.wrap(sets.sps))
            setByteBuffer("csd-1", ByteBuffer.wrap(sets.pps))
        }
        track = try {
            muxer.addTrack(format).also { muxer.start() }
        } catch (error: Throwable) {
            runCatching { muxer.release() }
            runCatching { descriptor?.close() }
            if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
            throw IllegalStateException("无法初始化 MP4 录像：${error.message}", error)
        }
        worker = Thread(::writeLoop, "nycdesk-camera-mp4").apply { isDaemon = true; start() }
    }

    /** Called from the camera stream reader; never performs disk I/O here. */
    fun offer(frame: VideoFrameAssembler.CompleteFrame) {
        if (!accepting) return
        val converted = H264Mp4Sample.fromAnnexB(frame.annexB)
        if (!converted.hasVideo || converted.bytes.isEmpty()) return
        if (!sawKeyframe && !frame.keyframe) return
        if (frame.keyframe) sawKeyframe = true
        val pts = frame.timestampMs.coerceAtLeast(0L) * 1_000L
        if (!queue.offer(Sample(converted.bytes, pts, frame.keyframe))) {
            failure = "录像写入速度跟不上摄像头帧率，已停止以避免生成不完整文件"
            accepting = false
        }
    }

    /** Stop accepting frames; the worker drains the bounded queue and finalizes the MP4. */
    fun stop() {
        accepting = false
    }

    @Suppress("TooGenericExceptionCaught", "NestedBlockDepth") // 媒体写线程必须兜底清理 muxer/FD，并完整回收失败文件。
    private fun writeLoop() {
        var error = failure
        try {
            while (accepting || queue.isNotEmpty()) {
                val sample = queue.poll(200, TimeUnit.MILLISECONDS) ?: continue
                val pts = sample.ptsUs.coerceAtLeast(lastPtsUs + 1L)
                val info = MediaCodec.BufferInfo().apply {
                    set(0, sample.bytes.size, pts, if (sample.keyframe) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
                }
                muxer.writeSampleData(track, ByteBuffer.wrap(sample.bytes), info)
                lastPtsUs = pts
            }
            error = failure
        } catch (t: Throwable) {
            accepting = false
            error = "录像失败：${t.message ?: t.javaClass.simpleName}"
        } finally {
            runCatching { muxer.stop() }.onFailure { if (error == null) error = "录像文件封装失败：${it.message}" }
            runCatching { muxer.release() }
            runCatching { descriptor?.close() }
            if (error == null) {
                if (Build.VERSION.SDK_INT >= 29) {
                    runCatching {
                        resolver.update(uri, ContentValues().apply {
                            put(MediaStore.Video.Media.IS_PENDING, 0)
                        }, null, null)
                    }.onFailure { error = "录像保存失败：${it.message}" }
                } else {
                    file?.let { android.media.MediaScannerConnection.scanFile(app, arrayOf(it.absolutePath), arrayOf("video/mp4"), null) }
                }
            }
            if (error != null) {
                if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
                onFinished(null, error)
            } else {
                onFinished(uri, null)
            }
        }
    }
}
