package com.nycdesk.app.media

import com.nycdesk.app.protocol.AnnexB
import com.nycdesk.app.protocol.H264Mp4Sample
import com.nycdesk.app.protocol.ParameterSetCache

import android.content.ContentValues
import android.content.Context
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.media.MediaMuxer
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.SystemClock
import android.provider.MediaStore
import android.os.ParcelFileDescriptor
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Bounded-queue H.264 recorder shared by the independent camera and desktop streams.
 *
 * The caller owns stream selection: camera frames and desktop frames must never be mixed.
 * The first muxed sample is accepted only when both the wire keyframe flag and an actual IDR
 * NAL agree. Codec-specific data is written in Annex-B form so MediaMuxer can build avcC.
 */
@Suppress("TooGenericExceptionCaught") // MediaMuxer/MediaStore 失败时必须统一回收 FD、muxer 与 pending 文件。
class H264Mp4Recorder(
    context: Context,
    width: Int,
    height: Int,
    sets: ParameterSetCache.Sets,
    private val kind: Kind = Kind.CAMERA,
    private val onFinished: (Uri?, String?) -> Unit,
) {
    enum class Kind(val fileTag: String, val label: String) {
        CAMERA("camera", "摄像头录像"),
        SCREEN("screen", "远程桌面录屏"),
    }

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
    @Volatile private var sawKeyframe = false
    private val timeline = Mp4RecordingTimeline()
    @Volatile private var stopRequestedAtNs = 0L
    private var lastPtsUs = -1L
    private var writtenSamples = 0L
    private var firstWrittenPtsUs = -1L
    private var finalTrackDurationUs = 0L
    private val worker: Thread

    init {
        require(width > 0 && height > 0) { "视频画面尺寸无效" }
        val sps = H264Mp4Sample.codecSpecificData(sets.sps)
        val pps = H264Mp4Sample.codecSpecificData(sets.pps)
        require(AnnexB.scan(sps).sps && AnnexB.scan(pps).pps) { "H.264 SPS/PPS 参数集无效" }

        val displayName = "NYCDesk-${kind.fileTag}-${System.currentTimeMillis()}.mp4"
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
            val opened = try {
                resolver.openFileDescriptor(uri, "w")
            } catch (error: Throwable) {
                resolver.delete(uri, null, null)
                throw error
            }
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
            // AVC codec-specific data must be supplied; bare NALs caused avcC to be omitted on tested devices.
            setByteBuffer("csd-0", ByteBuffer.wrap(sps))
            setByteBuffer("csd-1", ByteBuffer.wrap(pps))
        }
        track = try {
            muxer.addTrack(format).also { muxer.start() }
        } catch (error: Throwable) {
            runCatching { muxer.release() }
            runCatching { descriptor?.close() }
            if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
            throw IllegalStateException("无法初始化 MP4 录像：${error.message}", error)
        }
        worker = Thread(::writeLoop, "nycdesk-${kind.fileTag}-mp4").apply {
            isDaemon = true
            start()
        }
    }

    /** Called from the selected stream reader; never performs disk I/O here. */
    fun offer(frame: VideoFrameAssembler.CompleteFrame) {
        if (!accepting) return
        val converted = H264Mp4Sample.fromAnnexB(frame.annexB)
        if (!converted.hasVideo || converted.bytes.isEmpty()) return

        synchronized(this) {
            // stop() 与最后一次 offer() 串行化：不会在写线程已经观察到空队列并退出后，
            // 又有一个正在转换的帧被塞进队列，造成尾帧丢失或未封装文件。
            if (!accepting) return
            // The first sample must be a real IDR, not merely a wire flag. This guarantees stss[0] = 1.
            val isSyncSample = frame.keyframe && converted.hasIdr
            if (!sawKeyframe && !isSyncSample) return
            if (isSyncSample) sawKeyframe = true

            // Never use remote PTS as the MP4 timeline. The sender's frame-index clock can skip
            // elapsed time when unchanged desktop frames or overloaded frames are omitted.
            // A monotonic local clock also gives camera and screen recordings the same time base.
            val pts = timeline.nextPresentationTimeUs(SystemClock.elapsedRealtimeNanos())
            if (!queue.offer(Sample(converted.bytes, pts, isSyncSample))) {
                failure = "${kind.label}写入速度跟不上帧率，已停止以避免生成不完整文件"
                stopRequestedAtNs = SystemClock.elapsedRealtimeNanos()
                accepting = false
            }
        }
    }

    /** Stop accepting frames; the worker drains the bounded queue and finalizes the MP4. */
    @Synchronized
    fun stop() {
        if (!accepting) return
        if (!sawKeyframe && failure == null) {
            failure = "${kind.label}未收到有效 IDR 关键帧，未生成有效 MP4"
        }
        stopRequestedAtNs = SystemClock.elapsedRealtimeNanos()
        accepting = false
    }

    private fun writeLoop() {
        var error = failure
        try {
            drainQueuedSamples()
            error = failure
            if (error == null) appendEndOfStreamSample()
        } catch (t: Throwable) {
            accepting = false
            error = writeFailureText(t)
        }

        val finalError = Mp4OutputFinalizer(app, uri, file, descriptor, kind).finish(
            muxer = muxer,
            result = Mp4RecordingSummary(
                writtenSamples = writtenSamples,
                firstPtsUs = firstWrittenPtsUs,
                lastPtsUs = lastPtsUs,
                expectedDurationUs = finalTrackDurationUs,
                initialError = error,
            ),
        )
        onFinished(if (finalError == null) uri else null, finalError)
    }

    private fun drainQueuedSamples() {
        while (accepting || queue.isNotEmpty()) {
            val sample = queue.poll(200, TimeUnit.MILLISECONDS) ?: continue
            writeVideoSample(sample)
        }
    }

    private fun writeVideoSample(sample: Sample) {
        val pts = sample.ptsUs.coerceAtLeast(lastPtsUs + 1L)
        val info = MediaCodec.BufferInfo().apply {
            set(0, sample.bytes.size, pts, if (sample.keyframe) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
        }
        muxer.writeSampleData(track, ByteBuffer.wrap(sample.bytes), info)
        if (firstWrittenPtsUs < 0L) firstWrittenPtsUs = pts
        lastPtsUs = pts
        writtenSamples++
    }

    /** Complete the final video sample at the actual Stop time, including static-frame intervals. */
    private fun appendEndOfStreamSample() {
        if (writtenSamples == 0L) return
        val stopAt = stopRequestedAtNs.takeIf { it > 0L } ?: SystemClock.elapsedRealtimeNanos()
        val eosPtsUs = timeline.endPresentationTimeUs(stopAt)
            ?: throw IllegalStateException("录像时间轴未初始化")
        val endPts = maxOf(eosPtsUs, lastPtsUs + 1L)
        val eos = MediaCodec.BufferInfo().apply {
            set(0, 0, endPts, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
        }
        muxer.writeSampleData(track, ByteBuffer.allocate(0), eos)
        finalTrackDurationUs = endPts - firstWrittenPtsUs
        android.util.Log.i(
            "NYCDeskRecorder",
            "finalized kind=${kind.fileTag} samples=$writtenSamples " +
                "first_pts_us=$firstWrittenPtsUs last_pts_us=$lastPtsUs " +
                "eos_pts_us=$endPts duration_us=$finalTrackDurationUs",
        )
    }

    private fun writeFailureText(error: Throwable): String =
        "${kind.label}写入/封装失败：${error.message ?: error.javaClass.simpleName}" +
            "（samples=$writtenSamples，pts=$firstWrittenPtsUs..$lastPtsUs us）"


}

private data class Mp4RecordingSummary(
    val writtenSamples: Long,
    val firstPtsUs: Long,
    val lastPtsUs: Long,
    val expectedDurationUs: Long,
    val initialError: String?,
)

/** Final MP4 container validation and MediaStore publication, kept outside the recorder state machine. */
private class Mp4OutputFinalizer(
    private val app: Context,
    private val uri: Uri,
    private val file: File?,
    private val descriptor: ParcelFileDescriptor?,
    private val kind: H264Mp4Recorder.Kind,
) {
    private val resolver = app.contentResolver

    private data class SampleScan(
        val count: Long,
        val lastTimeUs: Long,
        val firstIsSync: Boolean,
        val error: String? = null,
    )

    fun finish(muxer: MediaMuxer, result: Mp4RecordingSummary): String? {
        var error = result.initialError
        runCatching { muxer.stop() }.onFailure {
            if (error == null) {
                error = "${kind.label} MP4 封装失败：${it.message}" +
                    "（samples=${result.writtenSamples}，pts=${result.firstPtsUs}..${result.lastPtsUs} us）"
            }
        }
        runCatching { muxer.release() }
        runCatching { descriptor?.close() }
        if (error == null) error = validateOutput(result.writtenSamples, result.expectedDurationUs)
        if (error == null) error = publishOutput()
        if (error != null) discardOutput()
        return error
    }

    private fun publishOutput(): String? {
        if (Build.VERSION.SDK_INT < 29) {
            file?.let {
                android.media.MediaScannerConnection.scanFile(
                    app, arrayOf(it.absolutePath), arrayOf("video/mp4"), null,
                )
            }
            return null
        }
        return runCatching {
            val updated = resolver.update(uri, ContentValues().apply {
                put(MediaStore.Video.Media.IS_PENDING, 0)
            }, null, null)
            check(updated == 1) { "MediaStore 未能发布录像文件（更新记录数=$updated）" }
        }.exceptionOrNull()?.let { "${kind.label}保存失败：${it.message}" }
    }

    private fun discardOutput() {
        if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
    }

    private fun validateOutput(writtenSamples: Long, expectedDurationUs: Long): String? {
        val extractor = MediaExtractor()
        return try {
            setExtractorSource(extractor)
            val trackIndex = findVideoTrack(extractor)
            if (trackIndex < 0) {
                "${kind.label}文件校验失败：MP4 中没有 H.264 视频轨道"
            } else {
                val format = extractor.getTrackFormat(trackIndex)
                extractor.selectTrack(trackIndex)
                val scan = scanVideoSamples(extractor, format)
                val durationUs = trackDurationUs(format)
                validateSampleScan(scan, writtenSamples, durationUs, expectedDurationUs)
            }
        } catch (error: IOException) {
            "${kind.label}文件校验失败：${error.message ?: error.javaClass.simpleName}"
        } catch (error: IllegalArgumentException) {
            "${kind.label}文件校验失败：${error.message ?: error.javaClass.simpleName}"
        } catch (error: IllegalStateException) {
            "${kind.label}文件校验失败：${error.message ?: error.javaClass.simpleName}"
        } catch (error: SecurityException) {
            "${kind.label}文件校验失败：${error.message ?: error.javaClass.simpleName}"
        } finally {
            runCatching { extractor.release() }
        }
    }

    private fun setExtractorSource(extractor: MediaExtractor) {
        if (Build.VERSION.SDK_INT >= 29) {
            extractor.setDataSource(app, uri, null)
        } else {
            extractor.setDataSource(file?.absolutePath ?: error("录像文件路径不存在"))
        }
    }

    private fun findVideoTrack(extractor: MediaExtractor): Int =
        (0 until extractor.trackCount).firstOrNull { index ->
            extractor.getTrackFormat(index).getString(MediaFormat.KEY_MIME) == MediaFormat.MIMETYPE_VIDEO_AVC
        } ?: -1

    private fun scanVideoSamples(extractor: MediaExtractor, format: MediaFormat): SampleScan {
        val capacity = if (format.containsKey(MediaFormat.KEY_MAX_INPUT_SIZE)) {
            format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE).toLong()
        } else {
            DEFAULT_SAMPLE_CAPACITY
        }
        if (capacity <= 0L) return SampleScan(0L, -1L, false, "视频轨道样本容量无效")
        if (capacity > MAX_SAMPLE_CAPACITY) {
            return SampleScan(0L, -1L, false, "视频样本容量异常（$capacity bytes）")
        }

        val buffer = ByteBuffer.allocateDirect(capacity.toInt())
        var count = 0L
        var lastTimeUs = -1L
        var firstIsSync = false
        var error: String? = null
        while (error == null) {
            buffer.clear()
            val sampleBytes = extractor.readSampleData(buffer, 0)
            if (sampleBytes <= 0) break
            val sampleTimeUs = extractor.sampleTime
            if (sampleTimeUs < 0L) {
                error = "视频样本缺少有效时间戳"
                break
            }
            if (count == 0L) {
                firstIsSync = extractor.sampleFlags and MediaExtractor.SAMPLE_FLAG_SYNC != 0
            } else if (sampleTimeUs <= lastTimeUs) {
                error = "视频样本时间戳没有严格递增"
                break
            }
            lastTimeUs = sampleTimeUs
            count++
            if (!extractor.advance()) break
        }
        return SampleScan(count, lastTimeUs, firstIsSync, error)
    }

    private fun trackDurationUs(format: MediaFormat): Long =
        if (format.containsKey(MediaFormat.KEY_DURATION)) format.getLong(MediaFormat.KEY_DURATION) else -1L

    private fun validateSampleScan(
        scan: SampleScan,
        writtenSamples: Long,
        durationUs: Long,
        expectedDurationUs: Long,
    ): String? = when {
        scan.error != null -> "${kind.label}文件校验失败：${scan.error}"
        scan.count == 0L -> "${kind.label}文件校验失败：无法读取视频样本"
        scan.count != writtenSamples ->
            "${kind.label}文件校验失败：MP4 样本数量不匹配（写入=$writtenSamples 读回=${scan.count}）"
        !scan.firstIsSync -> "${kind.label}文件校验失败：首个视频样本不是同步关键帧"
        durationUs <= 0L -> "${kind.label}文件校验失败：MP4 视频轨道时长为 0"
        durationUs <= scan.lastTimeUs ->
            "${kind.label}文件校验失败：容器时长未覆盖最后一个视频样本（duration=$durationUs last=${scan.lastTimeUs} us）"
        expectedDurationUs > 0L && durationUs + DURATION_TOLERANCE_US < expectedDurationUs ->
            "${kind.label}文件校验失败：容器时长短于实际录制区间（container=$durationUs expected=$expectedDurationUs us）"
        else -> null
    }

    private companion object {
        const val DEFAULT_SAMPLE_CAPACITY = 8L * 1024L * 1024L
        const val MAX_SAMPLE_CAPACITY = 64L * 1024L * 1024L
        const val DURATION_TOLERANCE_US = 1_000_000L
    }
}

/** Source-compatible name for older camera-only call sites. */
typealias CameraMp4Recorder = H264Mp4Recorder
