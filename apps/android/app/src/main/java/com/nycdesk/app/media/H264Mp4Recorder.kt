package com.nycdesk.app.media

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
import android.util.Log
import com.nycdesk.app.files.Mp4TrackSampleValidator
import com.nycdesk.app.protocol.AnnexB
import com.nycdesk.app.protocol.H264Mp4Sample
import com.nycdesk.app.protocol.Mp4RecordingTimeline
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Bounded-queue H.264 recorder shared by the independent camera and desktop streams.
 * 参数集与两路流（宽/高/SPS/PPS）都是逐项传的现场事实，收拢成对象只会多个壳。
 *
 * The caller owns stream selection: camera frames and desktop frames must never be mixed.
 * The first muxed sample is accepted only when both the wire keyframe flag and an actual IDR
 * NAL agree. Codec-specific data is Annex-B（带 4 字节起始码）的 csd-0=SPS、csd-1=PPS，
 * 由 MediaMuxer 自己拼 avcC —— 2026-12-17 真机（M2012K10C）实证：手拼 avcC 放 csd-0 会在
 * stop() 报 `Missing codec specific data`（-1007）；裸 NAL 不带起始码则 avcC 只剩 7 字节。
 * 两个方向都试过，Annex-B + 起始码是这台设备唯一吃得下的形态。
 * 另外：从 GOP 中间开始录、且一个样本都没写就 stop() 时，这台设备的 MediaMuxer 不报错、
 * 写出一个 stbl 为空的退化 moov——所以 stop() 时没收到 IDR 就按失败处理，宁可不出文件。
 */
@Suppress("TooGenericExceptionCaught", "LongParameterList") // MediaMuxer/MediaStore 失败必须统一回收；八个参数是现场事实（上下文/尺寸/两路参数集/流种类/回调），收拢成壳不减信息。
class H264Mp4Recorder(
    context: Context,
    width: Int,
    height: Int,
    sps: ByteArray,
    pps: ByteArray,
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
    private var probeLogged = false
    private val timeline = Mp4RecordingTimeline()
    @Volatile private var stopRequestedAtNs = 0L
    private var lastPtsUs = -1L
    private var firstWrittenPtsUs = -1L
    private var writtenSamples = 0L
    private var expectedTrackDurationUs = 0L
    private val worker: Thread

    val isFinalizing: Boolean get() = !accepting

    init {
        require(width > 0 && height > 0) { "视频画面尺寸无效" }
        // ParameterSetCache.Sets 存的是裸 NAL 本体（无起始码）：0x67=SPS、0x68=PPS。
        require(sps.size >= 4 && (sps[0].toInt() and 0x1F) == AnnexB.NAL_SPS) {
            "H.264 SPS 参数集无效（size=${sps.size}）"
        }
        require(pps.size >= 2 && (pps[0].toInt() and 0x1F) == AnnexB.NAL_PPS) {
            "H.264 PPS 参数集无效（size=${pps.size}）"
        }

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
            // 2026-12-17 真机（M2012K10C）实证：这台设备的 MPEG4Writer 对 AVC 轨道只认
            // Annex-B 形态的 csd-0=SPS、csd-1=PPS（自己拼 avcC）；把 42 字节的手拼
            // AVCDecoderConfigurationRecord 放进 csd-0 时，写入 7 个样本后在 stop() 报
            // `Missing codec specific data`（-1007），整个录像报废。裸 NAL 不带起始码
            // 同样不行（2026-12-16 现场：avcC 只剩 7 字节）——必须由 codecSpecificData
            // 补上 4 字节起始码。
            setByteBuffer("csd-0", ByteBuffer.wrap(H264Mp4Sample.codecSpecificData(sps)))
            setByteBuffer("csd-1", ByteBuffer.wrap(H264Mp4Sample.codecSpecificData(pps)))
        }
        track = try {
            muxer.addTrack(format).also { muxer.start() }
        } catch (error: Throwable) {
            runCatching { muxer.release() }
            runCatching { descriptor?.close() }
            if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
            throw IllegalStateException("无法初始化 MP4 录像：${error.message}", error)
        }
        Log.i(
            "NYCDESK",
            "mp4_start kind=${kind.fileTag} ${width}x$height sps=${sps.size} pps=${pps.size} csd=annexb",
        )
        worker = Thread(::writeLoop, "nycdesk-${kind.fileTag}-mp4").apply {
            isDaemon = true
            start()
        }
    }

    /** Called from the selected stream reader; never performs disk I/O here. */
    fun offer(frame: VideoFrameAssembler.CompleteFrame) {
        if (!accepting) return
        if (!probeLogged) {
            probeLogged = true
            val head = frame.annexB.take(24).joinToString("") { "%02x".format(it) }
            Log.i(
                "NYCDESK",
                "mp4_probe kind=${kind.fileTag} in_size=${frame.annexB.size} key=${frame.keyframe} head=$head",
            )
        }
        val converted = H264Mp4Sample.fromAnnexB(frame.annexB)

        synchronized(this) {
            // stop() 与最后一次 offer() 串行化：不会在写线程已经观察到空队列并退出后，
            // 又有一个正在转换的帧被塞进队列，造成尾帧丢失或未封装文件。
            if (!accepting) return
            // The first sample must be a real IDR, not merely a wire flag. This guarantees stss[0] = 1.
            val isSyncSample = frame.keyframe && converted.hasIdr
            if (!sawKeyframe && !isSyncSample) return
            if (isSyncSample) sawKeyframe = true
            val pts = timeline.nextPresentationTimeUs(SystemClock.elapsedRealtimeNanos())
            // 2026-12-17 真机（M2012K10C）实证：这台设备的 MPEG4Writer 对 writeSampleData
            // 的缓冲做 Annex-B 扫描——缓冲里没有起始码时，它把整个缓冲当一条 NAL 重新
            // 加总长度前缀写出（文件样本变成 `[总长][原缓冲]`，解不出任何画面）。
            // 所以样本**必须带起始码**：直接写原始 Annex-B 访问单元（SPS/PPS 在 IDR 帧
            // 里随行，合法且更稳），由 writer 自己转成长度前缀格式。AOSP 的 MPEG4Writer
            // 对 Annex-B 样本本来就有同一条转换路径，两种设备都吃得下。
            if (!queue.offer(Sample(frame.annexB, pts, isSyncSample))) {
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
                if (firstWrittenPtsUs < 0L) {
                    firstWrittenPtsUs = pts
                    Log.i("NYCDESK", "mp4_first_sample kind=${kind.fileTag} size=${sample.bytes.size} pts=$pts idr=${sample.keyframe}")
                }
                lastPtsUs = pts
                writtenSamples++
            }
            error = failure
            if (error == null) appendEndOfStreamSample()
        } catch (t: Throwable) {
            accepting = false
            error = "${kind.label}失败：${t.message ?: t.javaClass.simpleName}（samples=$writtenSamples，pts=$firstWrittenPtsUs..$lastPtsUs us）"
        } finally {
            runCatching { muxer.stop() }.onFailure {
                if (error == null) error = "${kind.label} MP4 封装失败：${it.message}"
            }
            runCatching { muxer.release() }
            runCatching { descriptor?.close() }
            if (error == null) {
                error = validateOutput(expectedTrackDurationUs)
            }
            if (error == null) {
                if (Build.VERSION.SDK_INT >= 29) {
                    runCatching {
                        val updated = resolver.update(uri, ContentValues().apply {
                            put(MediaStore.Video.Media.IS_PENDING, 0)
                        }, null, null)
                        check(updated == 1) { "MediaStore 未能发布录像文件（更新记录数=$updated）" }
                    }.onFailure { error = "${kind.label}保存失败：${it.message}" }
                } else {
                    file?.let {
                        android.media.MediaScannerConnection.scanFile(
                            app, arrayOf(it.absolutePath), arrayOf("video/mp4"), null,
                        )
                    }
                }
            }
            if (error != null) {
                Log.w("NYCDESK", "mp4_writer_error kind=${kind.fileTag} samples=$writtenSamples error=$error")
                if (Build.VERSION.SDK_INT >= 29) resolver.delete(uri, null, null) else file?.delete()
                onFinished(null, error)
            } else {
                Log.i(
                    "NYCDESK",
                    "mp4_done kind=${kind.fileTag} samples=$writtenSamples duration_us=$expectedTrackDurationUs",
                )
                onFinished(uri, null)
            }
        }
    }

    /** Add an EOS sample so MediaMuxer writes the real duration of the final video sample. */
    private fun appendEndOfStreamSample() {
        if (writtenSamples == 0L) return
        val endPts = maxOf(timeline.endPresentationTimeUs(stopRequestedAtNs) ?: return, lastPtsUs + 1L)
        muxer.writeSampleData(track, ByteBuffer.allocate(0), MediaCodec.BufferInfo().apply {
            set(0, 0, endPts, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
        })
        expectedTrackDurationUs = endPts - firstWrittenPtsUs
    }

    /**
     * Verify the finalized AVC track has a readable sync sample and a non-zero duration covering
     * the local monotonic recording interval.
     */
    private fun validateOutput(expectedDurationUs: Long): String? {
        val extractor = MediaExtractor()
        return try {
            if (Build.VERSION.SDK_INT >= 29) extractor.setDataSource(app, uri, null)
            else extractor.setDataSource(file?.absolutePath ?: error("录像文件路径不存在"))
            val track = (0 until extractor.trackCount).firstOrNull {
                extractor.getTrackFormat(it).getString(MediaFormat.KEY_MIME) == MediaFormat.MIMETYPE_VIDEO_AVC
            } ?: return "${kind.label}文件校验失败：MP4 中没有 H.264 视频轨道"
            val format = extractor.getTrackFormat(track)
            val durationUs = if (format.containsKey(MediaFormat.KEY_DURATION)) format.getLong(MediaFormat.KEY_DURATION) else -1L
            extractor.selectTrack(track)
            val capacity = if (format.containsKey(MediaFormat.KEY_MAX_INPUT_SIZE))
                format.getInteger(MediaFormat.KEY_MAX_INPUT_SIZE).toLong()
            else 8L * 1024L * 1024L
            require(capacity in 1L..64L * 1024L * 1024L) { "视频样本容量异常" }
            val validator = Mp4TrackSampleValidator(writtenSamples, expectedDurationUs)
            val sampleBuffer = ByteBuffer.allocateDirect(capacity.toInt())
            while (true) {
                val sampleSize = extractor.readSampleData(sampleBuffer.apply { clear() }, 0)
                if (sampleSize < 0) break
                val issue = validator.accept(
                    sampleSize = sampleSize,
                    presentationTimeUs = extractor.sampleTime,
                    isSyncSample = extractor.sampleFlags and MediaExtractor.SAMPLE_FLAG_SYNC != 0,
                )
                if (issue != null) return "${kind.label}文件校验失败：$issue"
                if (!extractor.advance()) break
            }
            validator.finish(durationUs)?.let { "${kind.label}文件校验失败：$it" }
        } catch (t: Throwable) {
            "${kind.label}文件校验失败：${t.message ?: t.javaClass.simpleName}"
        } finally {
            runCatching { extractor.release() }
        }
    }
}
