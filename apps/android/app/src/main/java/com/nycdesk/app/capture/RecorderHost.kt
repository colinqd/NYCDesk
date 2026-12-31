package com.nycdesk.app.capture

import android.content.Context
import com.nycdesk.app.media.H264Mp4Recorder
import com.nycdesk.app.media.VideoFrameAssembler
import com.nycdesk.app.media.VideoSize
import com.nycdesk.app.protocol.ParameterSetCache
import com.nycdesk.app.view.SessionDock

/** 一段录制需要的输入：这一路的画面尺寸与 H.264 参数集（没有参数集就写不出可播的 MP4）。 */
data class RecorderInput(val size: VideoSize, val sets: ParameterSetCache.Sets)

/** 摄像头录像按钮的三态投影：文案、可点、无障碍说明都由录制状态推。 */
data class CameraRecordUi(val text: String, val enabled: Boolean, val description: String)

/**
 * 录制宿主对外要的能力：都是「这一层拿不到、但录制必须知道」的东西（错误提示、参数集、
 * 关键帧请求、按钮重画）。之所以是接口而不是把 Activity 传进来：录制状态机不该知道界面在哪。
 */
interface RecorderUiHost {
    val context: Context

    /** 主线程投递（封装回调、按钮重画）。 */
    fun postUi(block: () -> Unit)

    /** 可见错误（控制页/画面页那条说明，不是 Toast）。 */
    fun showError(text: String)

    fun toast(text: String, long: Boolean)

    /** 立刻向宿主要一颗 IDR：从 GOP 中间开始录时，第一帧必须是 IDR 才会入库。 */
    fun requestKeyframe()

    /** 桌面流此刻的尺寸与参数集；null = 画面或参数集还没就绪。 */
    fun screenInput(): RecorderInput?

    /** 摄像头流此刻的尺寸与参数集；null = 摄像头关着或画面/参数集还没就绪。 */
    fun cameraInput(): RecorderInput?

    /** 摄像头录像按钮重画（文字/可点/说明）。 */
    fun renderCameraRecord(ui: CameraRecordUi)

    /** 远端桌面录像槽重画（图标/颜色/读屏说明）。 */
    fun renderScreenRecord(ui: SessionDock.RecordUi)
}

/**
 * 录像/截屏生命周期的接线：两块录制器（远端桌面 `SCREEN`、摄像头 `CAMERA`）的起停、
 * 帧投递、分辨率变化与销毁收尾。
 *
 * 为什么单独一层：这两个录制器的状态全是「谁先停了、谁的封装回调还没回来」这类时序问题，
 * 夹在 1 万行的 Activity 里时每次都要先分清哪一行是界面、哪一行是录制；搬出来之后
 * 界面只负责把按钮画成 [CameraRecordUi] 给的样子。
 *
 * 不变的口径：**停止即封装**（`stop()` 之后 MP4 还要在工作线程里写完才发出来），
 * 所以「按钮回到录像」只能由封装回调或显式置空来触发，不能在 stop() 当场就复位。
 */
class RecorderHost(private val host: RecorderUiHost) {
    // 帧投递在会话读线程上、状态改动在主线程上：两个字段都是 @Volatile（与搬出前一致）。
    @Volatile
    private var screen: H264Mp4Recorder? = null

    @Volatile
    private var camera: H264Mp4Recorder? = null

    /** 旧录像的异步封装回调不能清掉用户随后启动的新录像。 */
    @Volatile
    private var cameraToken: Any? = null

    /** 桌面录屏：开始 / 停止。 */
    @Suppress("TooGenericExceptionCaught") // 起录制时的平台异常（MediaCodec/MediaMuxer/IO）统一转成可见错误。
    fun toggleScreen() {
        val current = screen
        if (current != null) {
            if (current.isFinalizing) {
                host.toast("上一段桌面录屏仍在封装，请稍候", long = false)
                return
            }
            current.stop()
            renderScreenRecord()
            host.toast("正在完成 MP4 封装…", long = false)
            return
        }
        val input = host.screenInput()
        if (input == null) {
            // 参数集来自流内 SPS/PPS；没等到就主动要一颗 IDR，顺带把参数集带过来。
            host.requestKeyframe()
            host.showError("桌面画面或 H.264 参数集尚未就绪，已请求关键帧；画面更新后请再试")
            return
        }
        try {
            screen = H264Mp4Recorder(
                host.context,
                input.size.width,
                input.size.height,
                input.sets.sps,
                input.sets.pps,
                H264Mp4Recorder.Kind.SCREEN,
            ) { uri, error ->
                host.postUi {
                    screen = null
                    renderScreenRecord()
                    if (error != null) host.showError(error) else host.toast("桌面录屏已保存：$uri", long = true)
                }
            }
            // 录制从 GOP 中间开始时，第一帧必须是 IDR 才会入库——立刻向宿主要一颗，
            // 不等下一个 GOP 边界（这条请求宿主按 stream_id 分派给桌面编码器）。
            host.requestKeyframe()
            renderScreenRecord()
            host.toast("开始录制远端桌面", long = false)
        } catch (error: Throwable) {
            screen = null
            host.showError("无法开始录屏：${error.message ?: error.javaClass.simpleName}")
        }
    }

    /** 摄像头录像：开始 / 停止（不含桌面画面与声音，这是既有口径）。 */
    @Suppress("TooGenericExceptionCaught") // 同 toggleScreen：这里是唯一能把"起不来"讲给用户听的地方。
    fun toggleCamera() {
        val current = camera
        if (current != null) {
            current.stop()
            camera = null
            cameraToken = null
            renderCameraRecord()
            host.toast("正在完成 MP4 文件封装…", long = false)
            return
        }
        val input = host.cameraInput()
        if (input == null) {
            host.showError("摄像头画面或 H.264 参数集尚未就绪，请等待画面稳定后再录像")
            return
        }
        try {
            val token = Any()
            cameraToken = token
            camera = H264Mp4Recorder(
                host.context,
                input.size.width,
                input.size.height,
                input.sets.sps,
                input.sets.pps,
                H264Mp4Recorder.Kind.CAMERA,
            ) { uri, error ->
                host.postUi {
                    if (cameraToken === token) {
                        cameraToken = null
                        camera = null
                        renderCameraRecord()
                    }
                    if (error != null) host.showError(error) else host.toast("摄像头录像已保存：$uri", long = true)
                }
            }
            renderCameraRecord()
            host.toast("开始录制摄像头视频（不含桌面画面和声音）", long = false)
        } catch (error: Throwable) {
            camera = null
            cameraToken = null
            renderCameraRecord()
            host.showError("无法开始录像：${error.message ?: error.javaClass.simpleName}")
        }
    }

    /** 桌面流的一帧（会话读线程）。 */
    fun offerScreen(frame: VideoFrameAssembler.CompleteFrame) {
        screen?.offer(frame)
    }

    /** 摄像头流的一帧（会话读线程）。 */
    fun offerCamera(frame: VideoFrameAssembler.CompleteFrame) {
        camera?.offer(frame)
    }

    /**
     * 摄像头分辨率变了：正在录的那段必然不能继续（MP4 头里的尺寸写死），停掉并重画按钮。
     *
     * 返回 true 表示真的停了一段在录的 —— 调用方据此提示用户「请重新开始以生成完整视频」。
     */
    fun onCameraSizeChanged(previous: VideoSize?, current: VideoSize): Boolean {
        if (previous == null || previous == current || camera == null) return false
        camera?.stop()
        camera = null
        cameraToken = null
        host.postUi { renderCameraRecord() }
        return true
    }

    /** 摄像头关掉时（开关、断流、销毁）收尾：停止并让按钮回到「录像」。 */
    fun stopCamera() {
        camera?.stop()
        camera = null
        cameraToken = null
        renderCameraRecord()
    }

    /** 进程/Activity 销毁：两块录制器都要收尾，否则 MP4 永远等不到发布。 */
    fun stopAll() {
        camera?.stop()
        camera = null
        cameraToken = null
        screen?.stop()
        screen = null
    }

    /** 按当前状态重画底栏「录像」槽：录制中（screen 存在且未进入封装）= 红色停止方块。 */
    fun renderScreenRecord() = host.renderScreenRecord(SessionDock.recordUi(screen?.isFinalizing == false))

    /** 会话结束（断线/主动断开）收尾桌面录屏：停止封装，录像槽立即回到空闲；回调到达再清 recorder。 */
    fun stopScreen() {
        screen?.stop()
        renderScreenRecord()
    }

    /** 按当前状态重画摄像头录像按钮（只在界面已建好后调用）。 */
    fun renderCameraRecord() {
        val current = camera
        host.renderCameraRecord(
            CameraRecordUi(
                text = when {
                    current?.isFinalizing == true -> "封装中…"
                    current != null -> "停止"
                    else -> "录像"
                },
                enabled = current?.isFinalizing != true,
                description = if (current == null) "开始摄像头录像" else "停止摄像头录像",
            ),
        )
    }
}
