package com.nycdesk.app.media

import com.nycdesk.app.protocol.AnnexB
import com.nycdesk.app.protocol.ParameterSetCache

import android.media.MediaCodec
import android.media.MediaFormat
import android.view.Surface
import com.nycdesk.app.net.host.EncodedFrame

/**
 * 屏幕这一路的 H.264 编码器（`avc` + `COLOR_FormatSurface`）。
 *
 * 三件必须成立的事：
 *   1. **每个关键帧自带 SPS/PPS**：见 [AnnexB.ensureParameterSets]。缺了它，对端只能在
 *      「下一次重建/重连」时恢复，而用户看到的是一次黑屏。
 *   2. **降规格真的生效**：改宽高/帧率在 MediaCodec 上没有在线接口，只能重建编码器。
 *      「只改码率时用 `PARAMETER_KEY_VIDEO_BITRATE` 轻量生效」这条近路刻意不走：
 *      它的文档就写着是**提示**（部分设备静默忽略），于是同一条 `updateQuality` 会有两种
 *      行为，其中一种经常什么都不做——那正是「假装接受」的样子。代价是重建时两三帧的黑，
 *      换来的是「主控端看到的码率/分辨率就是它要的」。
 *   3. **重建时先接新后拆旧**：见 [VideoCodecSlot.ensure]。
 *
 * 线程：编码输出由编码器自己的线程读，[sink] 在**那条线程**上被调用（不做跨线程搬运，
 * 那会多一次拷贝与一个队列；上层只做「写进发送队列」这一件事）。
 */
class VideoEncoder(
    private val onInputSurfaceChanged: (Surface) -> Unit,
    private val onError: (String) -> Unit,
) {
    private val parameterSets = ParameterSetCache()
    private val slot = VideoCodecSlot<Surface> { spec ->
        H264SurfaceCodec(spec, parameterSets, ::emit, onError)
    }

    private var sink: ((EncodedFrame) -> Unit)? = null

    val currentSpec: VideoFormatSpec? get() = slot.spec
    val isRunning: Boolean get() = slot.current != null

    /** 启动或按新参数重建。返回是否真的（重新）建了编码器。 */
    fun start(spec: VideoFormatSpec, sink: (EncodedFrame) -> Unit): Boolean {
        this.sink = sink
        return applySpec(spec)
    }

    fun updateSpec(spec: VideoFormatSpec): Boolean = applySpec(spec)

    fun requestKeyframe() {
        slot.current?.requestKeyframe()
    }

    fun stop() {
        sink = null
        slot.close()
    }

    private fun applySpec(spec: VideoFormatSpec): Boolean {
        val rebuilt = try {
            slot.ensure(spec) { handle -> onInputSurfaceChanged(handle.inputSurface) }
        } catch (t: Throwable) {
            android.util.Log.w(
                "nycdesk",
                "host.encoder.error ${spec.width}x${spec.height}@${spec.fps} ${t.javaClass.simpleName}: ${t.message}",
                t,
            )
            onError("启动 H.264 编码器失败（${spec.width}x${spec.height}@${spec.fps}）：${t.message ?: t.javaClass.simpleName}")
            return false
        }
        // 新编码器的第一帧要等下一个 GOP（2 s）。主动要一个 IDR：重建之后对端立刻能恢复。
        if (rebuilt) slot.current?.requestKeyframe()
        return rebuilt
    }

    private fun emit(frame: EncodedFrame) {
        val sink = sink ?: return
        // 参数集只会在关键帧上出现（csd 除外），非关键帧不必扫一遍整帧。
        if (frame.keyframe || !parameterSets.hasParameterSets) parameterSets.observeAnnexB(frame.data)
        val data = AnnexB.ensureParameterSets(frame.data, parameterSets.prefix(), frame.keyframe)
        sink(if (data === frame.data) frame else frame.copy(data = data))
    }
}

/**
 * MediaCodec 的 AVC 编码器（surface 输入）。所有框架调用集中在这一个类里，
 * 参数映射与重建策略在 [VideoFormatSpec] / [VideoCodecSlot] 里，可 JVM 单测。
 */
class H264SurfaceCodec(
    override val spec: VideoFormatSpec,
    private val parameterSets: ParameterSetCache,
    private val onFrame: (EncodedFrame) -> Unit,
    private val onError: (String) -> Unit,
) : VideoCodecHandle<Surface> {
    private val codec: MediaCodec
    override val inputSurface: Surface
    private val thread: Thread

    @Volatile
    private var running = true

    init {
        val format = MediaFormat.createVideoFormat(spec.mime, spec.width, spec.height)
        for ((key, value) in spec.mediaFormatFields()) {
            when (value) {
                is Int -> format.setInteger(key, value)
                is String -> format.setString(key, value)
            }
        }
        val created = MediaCodec.createEncoderByType(spec.mime)
        val surface = try {
            created.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            // 必须先 createInputSurface 再 start：start 之后调用会抛 IllegalStateException。
            val input = created.createInputSurface()
            created.start()
            input
        } catch (t: Throwable) {
            runCatching { created.release() }
            throw t
        }
        codec = created
        inputSurface = surface
        thread = Thread(::drain, "nycd-h264-drain").apply {
            isDaemon = true
            start()
        }
    }

    override fun requestKeyframe() {
        if (!running) return
        runCatching {
            val params = android.os.Bundle()
            params.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            codec.setParameters(params)
        }
    }

    override fun close() {
        running = false
        if (Thread.currentThread() !== thread) thread.join(RELEASE_JOIN_MS)
        runCatching { codec.stop() }
        runCatching { codec.release() }
        runCatching { inputSurface.release() }
    }

    private fun drain() {
        val info = MediaCodec.BufferInfo()
        while (running) {
            val index = try {
                codec.dequeueOutputBuffer(info, DEQUEUE_TIMEOUT_US)
            } catch (t: Throwable) {
                if (running) onError("读取 H.264 编码输出失败：${t.message ?: t.javaClass.simpleName}")
                return
            }
            when {
                index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> observeCsd()
                index >= 0 -> if (!emit(index, info)) return
            }
        }
    }

    /** @return false 表示这一轮已经无法继续（调用方据此收工）。 */
    private fun emit(index: Int, info: MediaCodec.BufferInfo): Boolean {
        try {
            if (info.size <= 0) return true
            val buffer = codec.getOutputBuffer(index) ?: return true
            val data = ByteArray(info.size)
            buffer.position(info.offset)
            buffer.get(data, 0, info.size)
            if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                // 参数集也可能以「带 CODEC_CONFIG 标记的普通输出缓冲」形式出现：抄下来，不当一帧发。
                parameterSets.observeAnnexB(data)
                return true
            }
            val scan = AnnexB.scan(data)
            onFrame(
                EncodedFrame(
                    data = data,
                    // 厂商实现里 BUFFER_FLAG_KEY_FRAME 偶尔不置位，而 NAL 类型 5 是码流里的事实。
                    keyframe = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0 || scan.idr,
                    ptsUs = info.presentationTimeUs,
                    width = spec.width,
                    height = spec.height,
                    streamId = MediaStreams.SCREEN,
                ),
            )
            return true
        } catch (t: Throwable) {
            if (running) onError("取一帧编码输出失败：${t.message ?: t.javaClass.simpleName}")
            return false
        } finally {
            runCatching { codec.releaseOutputBuffer(index, false) }
        }
    }

    private fun observeCsd() {
        runCatching {
            val output = codec.outputFormat
            parameterSets.observeCsd(output.readCsd("csd-0"), output.readCsd("csd-1"))
        }
    }

    private fun MediaFormat.readCsd(key: String): ByteArray? {
        if (!containsKey(key)) return null
        val buffer = getByteBuffer(key) ?: return null
        val bytes = ByteArray(buffer.remaining())
        buffer.get(bytes)
        return bytes
    }

    private companion object {
        const val DEQUEUE_TIMEOUT_US = 10_000L
        const val RELEASE_JOIN_MS = 500L
    }
}
