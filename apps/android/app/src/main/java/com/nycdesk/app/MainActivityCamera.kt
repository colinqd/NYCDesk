@file:Suppress("TooManyFunctions") // 拆分自 MainActivity 的扩展函数文件；按内聚切分后仍超过单文件 11 个函数的上限。

package com.nycdesk.app

import android.app.*
import android.content.*
import android.content.pm.*
import android.graphics.*
import android.graphics.drawable.*
import android.media.*
import android.media.projection.*
import android.net.*
import android.os.*
import android.provider.*
import android.text.*
import android.util.*
import android.view.*
import android.view.inputmethod.*
import android.widget.*
import android.window.*
import com.nycdesk.app.capture.*
import com.nycdesk.app.clipboard.*
import com.nycdesk.app.connect.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.files.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.view.*
import java.io.*
import java.net.*
import java.util.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*
import kotlin.math.*

/**
 * 摄像头浮窗（第二路视频流 stream_id=1）—— **整个会话唯一的一块画布**。
 *
 * 用户 2026-12-14 两句话定形：先是「需要使用的播放画布是在文件按钮下面」，随后是
 * 「显示画布不是浮动的可移动，也不能进行缩放，所以显示不全」。所以入口留在控制页的通道卡
 * （「文件互传」那一行就是入口），画面本身做成**浮窗**：可拖、可 pinch 缩放、位置与尺寸
 * 持久化、越界自动拉回（几何判据全在 [CameraWindowLayout]，纯 JVM 单测）。
 *
 * 呈现细节（TextureView、底色在父容器、letterbox）都在 [CameraCanvasView] 里 —— 那里有
 * 自己的用例，因为 2026-12-14 一次 `TextureView.setBackgroundColor` 把整个 App 崩在
 * `onCreate` 上，而这条路径原先没有任何测试碰过。
 */
internal fun MainActivity.buildCameraWindow(): View {
    val bar = cameraTitleBarPx()
    val window = FrameLayout(this).apply {
        background = roundedBox(Color.parseColor("#E60D1117"))
        visibility = View.GONE
        contentDescription = "摄像头浮窗"
        isClickable = true
    }
    cameraWindow = window
    window.elevation = dp(24).toFloat()
    window.translationZ = dp(24).toFloat()
    val canvas = CameraCanvasView(
        this,
        onSurfaceAvailable = { surface ->
            // 画布只有一块：SurfaceTexture 可用了、摄像头开着，就该接流 —— 没有第二块面要挑。
            if (mediaSwitches.camera.isOn) launchCameraDecoder(surface)
        },
        onSurfaceGone = { surface -> cameraPlayback.onSurfaceGone(surface) },
    ).apply {
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
        ).apply { bottomMargin = bar }
    }
    cameraCanvas = canvas
    window.addView(canvas)

    cameraTitle = TextView(this).apply {
        text = "摄像头"
        textSize = 12f
        setTextColor(Color.parseColor("#C9D1D9"))
        setPadding(dp(8), 0, dp(180), 0)
        gravity = Gravity.CENTER_VERTICAL
        layoutParams = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, bar,
        )
    }
    window.addView(cameraTitle)
    window.addView(barButton("截图") { captureCameraScreenshot() }.apply {
        contentDescription = "保存摄像头截图"
        layoutParams = FrameLayout.LayoutParams(dp(44), bar).apply {
            gravity = Gravity.TOP or Gravity.END
            rightMargin = dp(128)
        }
        textSize = 10f
    })
    cameraRecordButton = barButton("录像") { toggleCameraRecording() }.apply {
        contentDescription = "开始或停止摄像头录像"
        layoutParams = FrameLayout.LayoutParams(dp(44), bar).apply {
            gravity = Gravity.TOP or Gravity.END
            rightMargin = dp(84)
        }
        textSize = 10f
    }
    window.addView(cameraRecordButton)
    window.addView(barButton("复位") { resetCameraWindow() }.apply {
        contentDescription = "摄像头浮窗复位：回到默认位置与大小"
        layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, bar).apply {
            gravity = Gravity.TOP or Gravity.END
            rightMargin = bar
        }
        textSize = 11f
    })
    window.addView(TextView(this).apply {
        text = "×"
        textSize = 16f
        gravity = Gravity.CENTER
        setTextColor(Color.parseColor("#F0F6FC"))
        contentDescription = "关闭摄像头（同时关闭被控端摄像头）"
        layoutParams = FrameLayout.LayoutParams(bar, bar).apply {
            gravity = Gravity.TOP or Gravity.END
        }
        setOnClickListener { onCameraWindowClose() }
    })
    attachCameraWindowGestures(window)
    return window
}

/** 标题条高度：够放下「复位」与 × 的点击热区，又不白占画面。 */
internal fun MainActivity.cameraTitleBarPx(): Int = dp(32)

/** 当下可视区（宿主容器的尺寸 + 画面比例 + 标题条）：拖动与缩放都按同一份几何算。 */
internal fun MainActivity.cameraViewport(): CameraViewport =
    CameraViewport(sessionHost.width, sessionHost.height, cameraAspect, cameraTitleBarPx())

/**
 * 拖动 + pinch：位移换算成交给 [CameraWindowLayout] 的像素，几何与夹取都在那里。
 *
 * × 与「复位」是子 View，会先把事件吃掉，所以拖动/缩放只落在画面与标题条上（正是用户
 * 说的「拖动标题栏/画面」）。
 */
internal fun MainActivity.attachCameraWindowGestures(window: View) {
    val scaleDetector = ScaleGestureDetector(
        this,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val factor = detector.scaleFactor
                if (!factor.isFinite() || factor <= 0f) return false
                cameraWindowPlace = CameraWindowLayout.scale(
                    cameraWindowPlace,
                    factor,
                    cameraViewport(),
                )
                placeCameraWindow()
                return true
            }

            override fun onScaleEnd(detector: ScaleGestureDetector) = persistCameraWindowPlace()
        },
    )
    var lastX = 0f
    var lastY = 0f
    window.setOnTouchListener { _, ev ->
        scaleDetector.onTouchEvent(ev)
        if (scaleDetector.isInProgress) {
            lastX = ev.rawX
            lastY = ev.rawY
            return@setOnTouchListener true
        }
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastX = ev.rawX
                lastY = ev.rawY
            }
            MotionEvent.ACTION_MOVE -> {
                val dx = (ev.rawX - lastX).toInt()
                val dy = (ev.rawY - lastY).toInt()
                lastX = ev.rawX
                lastY = ev.rawY
                if (dx != 0 || dy != 0) {
                    cameraWindowPlace = CameraWindowLayout.drag(
                        cameraWindowPlace,
                        dx,
                        dy,
                        cameraViewport(),
                    )
                    placeCameraWindow()
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> persistCameraWindowPlace()
        }
        true
    }
}

// ================= 远端桌面截图 / 录屏（用户 2026-12-15 明确语义） =================
//
// 与摄像头那两枚按钮**不是同一件事**：用户原话「远程画面里面的截图/录像按钮必须是对远程
// 桌面的录像和截图」。所以这里做的是：
//   * 截图：从视频 SurfaceView 用 PixelCopy 拷一帧 → PNG（相册 Pictures/NYCDesk）；
//   * 录屏：把**桌面流**的 H.264 帧直接封装成 MP4（不重编码），重建时先要一颗 IDR，
//     并把桌面流自己的 SPS/PPS 写进 avcC —— 这正是摄像头录像「放不出来」的 P1 修法。

/** 桌面截图：PixelCopy 拿 SurfaceView 当前这一帧。 */
@Suppress("TooGenericExceptionCaught") // MediaStore/IO 的平台异常统一转成可见错误；这里只做保存与提示。
internal fun MainActivity.captureRemoteScreenshot() {
    if (!isVideoSurfaceInitialized() || videoSurface.width <= 0 || videoSurface.height <= 0) {
        showError("桌面画面尚未就绪，无法截图")
        return
    }
    val bitmap = Bitmap.createBitmap(videoSurface.width, videoSurface.height, Bitmap.Config.ARGB_8888)
    val handler = Handler(Looper.getMainLooper())
    PixelCopy.request(
        videoSurface,
        bitmap,
        { result ->
            if (result != PixelCopy.SUCCESS) {
                bitmap.recycle()
                showError("桌面截图失败（PixelCopy=$result）")
                return@request
            }
            Thread({
                try {
                    val uri = CameraScreenshotStore.save(this, bitmap, source = "screen")
                    runOnUiThread {
                        Toast.makeText(this, "桌面截图已保存：$uri", Toast.LENGTH_LONG).show()
                    }
                } catch (error: Throwable) {
                    runOnUiThread { showError("截图保存失败：${error.message ?: error.javaClass.simpleName}") }
                } finally {
                    bitmap.recycle()
                }
            }, "nycdesk-desktop-screenshot").start()
        },
        handler,
    )
}

@Suppress("TooGenericExceptionCaught") // MediaStore/IO 的平台异常统一转成可见错误；这里只做保存与提示。
internal fun MainActivity.captureCameraScreenshot() {
    if (!isCameraCanvasInitialized() || !mediaSwitches.camera.isOn) {
        showError("摄像头当前没有画面，无法截图")
        return
    }
    val bitmap = cameraCanvas.textureView.getBitmap()
    if (bitmap == null) {
        showError("摄像头画面尚未就绪，无法截图")
        return
    }
    Thread({
        try {
            val uri = CameraScreenshotStore.save(this, bitmap)
            runOnUiThread {
                Toast.makeText(this, "截图已保存：$uri", Toast.LENGTH_LONG).show()
            }
        } catch (error: Throwable) {
            runOnUiThread { showError("截图保存失败：${error.message ?: error.javaClass.simpleName}") }
        } finally {
            bitmap.recycle()
        }
    }, "nycdesk-camera-screenshot").start()
}

/** 桌面录屏 / 摄像头录像的起停都在 [RecorderHost]；这里只剩接线。 */
internal fun MainActivity.toggleScreenRecording() {
    recorderHost.toggleScreen()
}

internal fun MainActivity.toggleCameraRecording() {
    recorderHost.toggleCamera()
}

internal fun MainActivity.resetCameraWindow() {
    cameraWindowPlace = CameraWindowLayout.defaultPlace()
    placeCameraWindow()
    persistCameraWindowPlace()
}

/** 浮窗的 ×：关掉被控端摄像头（不是"收起窗口"——画面没了但摄像头还亮着是最坏的状态）。 */
internal fun MainActivity.onCameraWindowClose() {
    val reason = mediaSwitches.toggleCamera(session)
    Log.i(TAG, "camera_window_close phase=" + mediaSwitches.camera.phase + " reason=" + (reason ?: "-"))
    if (reason != null) showError(reason) else clearErrorIfMedia()
    applyMediaUi()
}

internal fun MainActivity.loadCameraWindowPlace(): CameraWindowPlace {
    val prefs = getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    return CameraWindowLayout.decode(
        prefs.getFloat(KEY_CAMERA_WINDOW_X, -1f),
        prefs.getFloat(KEY_CAMERA_WINDOW_Y, -1f),
        prefs.getFloat(KEY_CAMERA_WINDOW_W, -1f),
    )
}

internal fun MainActivity.persistCameraWindowPlace() {
    if (cameraWindowPlace.widthFraction <= 0f) return
    getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit()
        .putFloat(KEY_CAMERA_WINDOW_X, cameraWindowPlace.leftFraction)
        .putFloat(KEY_CAMERA_WINDOW_Y, cameraWindowPlace.topFraction)
        .putFloat(KEY_CAMERA_WINDOW_W, cameraWindowPlace.widthFraction)
        .apply()
}

/** 按当前摆放（比例）与会话层尺寸摆浮窗；夹过之后把比例写回，下一次排版从合法值开始。 */
internal fun MainActivity.placeCameraWindow() {
    if (!isCameraWindowInitialized() || !isSessionHostInitialized()) return
    if (cameraWindow.visibility != View.VISIBLE) return
    if (sessionHost.width <= 0 || sessionHost.height <= 0) return
    val rect = CameraWindowLayout.rect(cameraWindowPlace, cameraViewport())
    if (rect.isEmpty) return
    cameraWindow.layoutParams = FrameLayout.LayoutParams(rect.width, rect.height).apply {
        leftMargin = rect.left
        topMargin = rect.top
    }
    cameraWindowPlace = CameraWindowPlace(
        leftFraction = rect.left.toFloat() / sessionHost.width,
        topFraction = rect.top.toFloat() / sessionHost.height,
        widthFraction = rect.width.toFloat() / sessionHost.width,
    )
}

/**
 * 浮窗的显隐与接流：**唯一**入口，状态从 [MediaSwitches.camera] 推（界面不自己攒一份）。
 *
 * 每次进入「开着」都要把计时与读数归零：上一轮的首帧兜底/问题文案属于上一轮，
 * 留着会让第二轮一开就说「4 秒没有画面」。位置与尺寸从持久化读回，所以「下次打开还是
 * 上次摆的样子」。
 */
internal fun MainActivity.applyCameraWindow() {
    if (!isCameraWindowInitialized()) return
    val on = mediaSwitches.camera.isOn
    val wasVisible = cameraWindow.visibility == View.VISIBLE
    if (on && !wasVisible) {
        cameraStartedAtMs = SystemClock.elapsedRealtime()
        cameraFirstFrame = false
        cameraShownFrames = 0
        cameraLastSize = null
        cameraProblem = ""
        lastCameraFrames = session?.cameraFrames ?: 0L
        cameraWindowPlace = loadCameraWindowPlace()
        cameraWatchHandler.removeCallbacks(cameraWatchTick)
        cameraWatchHandler.postDelayed(cameraWatchTick, CAMERA_WATCH_TICK_MS)
    }
    cameraWindow.visibility = if (on) View.VISIBLE else View.GONE
    if (!on) {
        cameraStartedAtMs = 0
        recorderHost.stopCamera()
        // 停流 = 这一路的边界：把缓存的参数集一起清掉（与 `VideoReceivePath.release` 同一条
        // 纪律）。被控端下一次可能换分辨率/换设备，按上一场那套 SPS configure 出来的解码器
        // 尺寸与切分都是错的 —— 那比「没有参数集」更糟（COL-264）。
        cameraPlayback.release()
        session?.resetCameraSets()
        cameraWatchHandler.removeCallbacks(cameraWatchTick)
        return
    }
    placeCameraWindow()
    // 摄像头窗口在桌面视频和控制页之上；SurfaceView 的媒体层级由 buildStage 明确设定。
    cameraWindow.bringToFront()
    // 浮窗刚变可见时 SurfaceTexture 还没建好（`onSurfaceTextureAvailable` 随后才来）：
    // 已经有效就直接绑。已有解码器时不重建（判据在 [CameraSurfaceGate]）。
    val surface = cameraCanvas.surface
    if (surface != null &&
        CameraSurfaceGate.shouldLaunch(
            panelVisible = on,
            surfaceValid = surface.isValid,
            hasDecoder = cameraPlayback.hasDecoder(),
        )
    ) {
        launchCameraDecoder(surface)
    }
}

/** 给摄像头画布接一个解码器（与桌面那一块同一个 [VideoDecoder]，只是 Surface 不同）。 */
internal fun MainActivity.launchCameraDecoder(surface: android.view.Surface) {
    runOnUiThread {
        if (!connected || !isCameraCanvasInitialized()) return@runOnUiThread
        if (!mediaSwitches.camera.isOn) return@runOnUiThread
        val created = cameraPlayback.onSurfaceReady(surface) {
            VideoDecoder(
                surface = surface,
                onFirstFrame = {
                    cameraFirstFrame = true
                    cameraProblem = ""
                    mediaSwitches.camera.noteProblem("")
                    Log.i(
                        TAG,
                        "camera_first_frame frames=" + cameraShownFrames +
                            " delivered=" + cameraPlayback.framesDelivered +
                            " size=" + (cameraLastSize?.let { it.width.toString() + "x" + it.height }
                                ?: "unknown"),
                    )
                    runOnUiThread { applyMediaUi() }
                },
                onError = { message ->
                    cameraProblem = CameraProblemText.reason(
                        hasDecoder = true,
                        framesSeen = cameraShownFrames,
                        decoderError = message,
                    )
                    Log.w(TAG, "camera_decoder_failed reason=$message")
                    runOnUiThread {
                        mediaSwitches.camera.noteProblem(cameraProblem)
                        showError(cameraProblem)
                        applyMediaUi()
                    }
                },
                onVideoSizeChanged = { size ->
                    if (size.width > 0 && size.height > 0) {
                        val previousSize = cameraLastSize
                        cameraLastSize = size
                        if (recorderHost.onCameraSizeChanged(previousSize, size)) {
                            runOnUiThread {
                                Toast.makeText(this, "摄像头分辨率发生变化，已停止当前录像；请重新开始以生成完整视频。", Toast.LENGTH_LONG).show()
                            }
                        }
                        runOnUiThread {
                            cameraAspect = size.width.toFloat() / size.height.toFloat()
                            cameraCanvas.applyVideoSize(size.width, size.height)
                            placeCameraWindow()
                        }
                    }
                },
                // 闸门在等 IDR 时向对端要**摄像头那一路**的一颗（NYCD-256）：不问的话
                // 只能等下一个 GOP（2 秒），而现场是那块解码器一个 IDR 都没等到。
                onWaitingForIdr = { session?.onCameraWaitingForIdr() },
                // 提示值取被控端摄像头的默认格式：模拟机的软解会把提示值当真实尺寸报一次，
                // 用 1920x1080 提示会让 4:3 的画面按 16:9 摆（脸被拉宽）。
                hintWidth = 640,
                hintHeight = 480,
                // 摄像头这一路**自己**的参数集（不是桌面那份）：中途新建的解码器要能
                // 在 configure 时就拿到 SPS/PPS，不靠对端下一颗 IDR 重发（COL-264/NYCD-256）。
            ).apply { diagLabel = "camera" }.withParameterSets(session?.cameraSets).also { it.start() }
        }
        if (created) {
            // 「有没有画面」要能从日志分辨：绑的是哪一块 Surface、之前已经交付了几帧。
            // 2026-12-14 的现场里这两样都读不出来，只能靠猜。
            Log.i(
                TAG,
                "camera_decoder_bind surface=" + System.identityHashCode(surface) +
                    " canvas=" + (cameraCanvas.surface?.let { System.identityHashCode(it) } ?: 0) +
                    " delivered=" + cameraPlayback.framesDelivered +
                    " in=" + cameraPlayback.framesIn,
            )
        }
    }
}

/**
 * 首帧兜底：被控端答应了 `Streaming` 不等于帧到了主控端。
 *
 * 用户 2026-12-09 报的正是「点了没画面」—— 那一刻界面上的画布是空的、没有任何解释。
 * 这里按时间判（与桌面的 [FirstFrameWatchdog] 同一条纪律）：等不到就说等不到，
 * 并把原因挂到控制页「摄像头」那一行的副标题上（画布自己没有文字位）。
 *
 * 节拍由 [cameraWatchTick] 驱动：它跟着画布而不是跟着画面页 —— 2026-12-14 的现场
 * 正是「停在控制页、画布黑着」，而这一支从来没跑过。
 */
internal fun MainActivity.watchCameraFirstFrame() {
    if (cameraStartedAtMs <= 0L || cameraFirstFrame) return
    val waited = SystemClock.elapsedRealtime() - cameraStartedAtMs
    if (waited < CAMERA_FIRST_FRAME_MS) return
    // 四种「没有画面」的成因各说各的（见 CameraProblemText）：这句话要能指向唯一下一跳。
    val problem = CameraProblemText.reason(
        hasDecoder = cameraPlayback.hasDecoder(),
        framesSeen = session?.cameraFrames ?: 0L,
    )
    if (cameraProblem == problem) return
    cameraProblem = problem
    // 画布没有文字位了：这句话落在控制页「摄像头」那一行的副标题上（唯一的读数位）。
    mediaSwitches.camera.noteProblem(problem)
    // 装配器收到的**整帧数**与**真交给解码器的帧数**要一起打：assembled>0 而 delivered=0
    // 说明帧在半路被丢掉（没有解码器 / 分发判据）；两者都 >0 才是码流或解码器的问题。
    // 2026-12-14 的现场只有前者，于是谁也说不清那块黑画布里缺了哪一跳。
    Log.w(
        TAG,
        "camera_no_frame waited_ms=" + waited +
            " assembled_frames=" + (session?.cameraFrames ?: 0L) +
            " delivered=" + cameraPlayback.framesDelivered +
            " decoder=" + cameraPlayback.hasDecoder() +
            " reason=" + problem,
    )
    applyMediaUi()
}
