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
        // 2026-12-16 现场：录出的 MP4 里 `avcC` 只有 7 字节（numSPS=0/numPPS=0），
        // ffprobe 每个包报 `missing picture` —— 播放器一片空白。根因是把两个裸 NAL
        // 分别塞进 csd-0/csd-1，MediaMuxer 在部分版本上不会替我们拼 AVCDecoderConfigurationRecord。
        // 这里自己拼好 avcC 再交给 MediaMuxer（这是 AVC 轨道 kKeyAVCC 的正式结构）。
        require(sets.sps.size >= 4 && sets.pps.size >= 2) {
            "参数集不完整（sps=${sets.sps.size} pps=${sets.pps.size}），拒绝写一个放不出来的录像"
        }
        // 取证：参数集到底多大（2026-12-16 现场 avcC 只写了 7 字节，需要区分
        // 「参数集本身为空」与「MediaMuxer 没认出 csd 格式」）。
        android.util.Log.i(
            "NYCDESK",
            "mp4_csd sps=" + sets.sps.size + " pps=" + sets.pps.size +
                " spsHead=" + (if (sets.sps.isEmpty()) "empty" else Integer.toHexString(sets.sps[0].toInt() and 0xFF)),
        )
        // 实证（2026-12-16 10:11 真机）：参数集本身是好的（`mp4_csd sps=25 pps=4 spsHead=67`），
        // 但把裸 SPS/PPS 分别塞 csd-0/csd-1 时，MediaMuxer 写出的文件 width=0/height=0、
        // avcC 只剩 7 字节 —— 它把 csd-0 当 AVCDecoderConfigurationRecord 解析了。
        // 所以这里必须自己拼好 avcC 再交进去。
        require(sets.sps.size >= 4 && sets.pps.size >= 2) {
            "参数集不完整（sps=${sets.sps.size} pps=${sets.pps.size}），拒绝写一个放不出来的录像"
        }
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
            setByteBuffer("csd-0", ByteBuffer.wrap(avcConfigRecord(sets.sps, sets.pps)))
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

    /**
     * `AVCDecoderConfigurationRecord`（MP4 里 `avcC` 的内容）。
     *
     * [sps]/[pps] 都是**带 NAL 头**的裸 NAL（0x67 / 0x68 开头），与 [ParameterSetCache.snapshot] 一致。
     * lengthSizeMinusOne=3：样本里的每个 NAL 前面是 4 字节长度（与 [H264Mp4Sample] 的写法一致）。
     */
    private fun avcConfigRecord(sps: ByteArray, pps: ByteArray): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        out.write(1)                                  // configurationVersion
        out.write(sps[1].toInt() and 0xFF)            // AVCProfileIndication
        out.write(sps[2].toInt() and 0xFF)            // profile_compatibility
        out.write(sps[3].toInt() and 0xFF)            // AVCLevelIndication
        out.write(0xFF)                               // 6 bits reserved + lengthSizeMinusOne=3
        out.write(0xE1)                               // 3 bits reserved + numOfSequenceParameterSets=1
        out.write((sps.size ushr 8) and 0xFF)
        out.write(sps.size and 0xFF)
        out.write(sps)
        out.write(1)                                  // numOfPictureParameterSets
        out.write((pps.size ushr 8) and 0xFF)
        out.write(pps.size and 0xFF)
        out.write(pps)
        return out.toByteArray()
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
