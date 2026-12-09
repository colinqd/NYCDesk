package com.nycdesk.app.media

import android.content.Context
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.projection.MediaProjection
import android.os.Handler
import android.os.HandlerThread
import android.util.DisplayMetrics
import android.view.Display
import android.view.Surface

/**
 * 屏幕采集：`MediaProjection` → `VirtualDisplay` → 编码器的输入 Surface。
 *
 * 这里是**唯一**碰 `VirtualDisplay` 的地方，它负责三件屏幕事件：
 *   1. **旋转 / 分辨率变化**：`DisplayManager` 报显示变化 → 重新读真实尺寸 → 变了就通知上层
 *      重建编码器（[onSourceSizeChanged]）。不做这件事的话，横竖屏切换之后 VirtualDisplay
 *      还在按旧尺寸镜像，画面被拉伸/裁掉，而链路上一个错误都不会有。
 *   2. **授权被系统撤销**（[MediaProjection.Callback.onStop]）：立刻释放 VirtualDisplay 并
 *      **上报一次**（[onRevoked]）。不报的话用户看到的是「静默黑屏」：主控端以为还在流，
 *      被控端 UI 以为还在共享。状态流转本身在 [CaptureState]，这里只负责把事件交上去。
 *   3. **重建编码器之后的 Surface 改指**（[retarget]）：先接新 Surface 再释放旧编码器，
 *      顺序由调用方保证（[VideoCodecSlot.ensure]）。
 *
 * 线程：所有显示回调都投到自己那条 HandlerThread 上——`createVirtualDisplay` 与
 * `resize` 是几十毫秒级的系统调用，放在主线程会让主控端的手势/动画掉帧。
 *
 * 不 `stop()` 传进来的 [MediaProjection]：它的生命周期属于授权方（会话宿主），
 * 这里只是它的一个消费者。谁创建、谁回收。
 */
class ScreenCapture(
    context: Context,
    private val projection: MediaProjection,
    private val onSourceSizeChanged: (VideoSize) -> Unit,
    private val onRevoked: () -> Unit,
) {
    private val displayManager: DisplayManager? =
        context.applicationContext.getSystemService(DisplayManager::class.java)
    private val handlerThread = HandlerThread("nycd-screen").apply { start() }
    private val handler = Handler(handlerThread.looper)

    private var virtualDisplay: VirtualDisplay? = null
    private var lastSource: VideoSize? = null

    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            handler.post {
                releaseDisplay()
                onRevoked()
            }
        }
    }

    private val displayListener = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(displayId: Int) = Unit

        override fun onDisplayRemoved(displayId: Int) = Unit

        override fun onDisplayChanged(displayId: Int) {
            if (displayId != Display.DEFAULT_DISPLAY) return
            handler.post { notifyIfSourceSizeChanged() }
        }
    }

    /** 当前屏幕（按当前朝向）的真实像素尺寸；取不到时为 0×0。 */
    fun sourceSize(): VideoSize = readSourceSize()

    /**
     * 建 VirtualDisplay 并开始镜像到 [surface]。
     *
     * @param size 编码尺寸（[ScreenGeometry.captureSize] 的结果）。VirtualDisplay 就按这个尺寸
     *             出图——镜像目标比屏幕小的时候由系统缩放，这也是我们夹分辨率的唯一手段。
     */
    fun start(surface: Surface, size: VideoSize): Boolean {
        if (size.width < 2 || size.height < 2) return false
        if (virtualDisplay != null) return retarget(surface)
        projection.registerCallback(projectionCallback, handler)
        displayManager?.registerDisplayListener(displayListener, handler)
        val created = projection.createVirtualDisplay(
            DISPLAY_NAME,
            size.width,
            size.height,
            densityDpi(),
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
            surface,
            null,
            handler,
        ) ?: return false
        virtualDisplay = created
        lastSource = readSourceSize()
        return true
    }

    /** 编码器重建之后把镜像改指到新 Surface（不动尺寸）。 */
    fun retarget(surface: Surface): Boolean {
        val display = virtualDisplay ?: return false
        display.surface = surface
        return true
    }

    /** 输出尺寸变化（降规格、旋转）。只 resize，不重建 VirtualDisplay——重建会多黑几百毫秒。 */
    fun resize(size: VideoSize): Boolean {
        val display = virtualDisplay ?: return false
        if (size.width < 2 || size.height < 2) return false
        display.resize(size.width, size.height, densityDpi())
        lastSource = readSourceSize()
        return true
    }

    fun stop() {
        releaseDisplay()
        displayManager?.unregisterDisplayListener(displayListener)
        runCatching { projection.unregisterCallback(projectionCallback) }
        handlerThread.quitSafely()
    }

    private fun releaseDisplay() {
        val display = virtualDisplay ?: return
        virtualDisplay = null
        runCatching { display.release() }
    }

    private fun notifyIfSourceSizeChanged() {
        val current = readSourceSize()
        if (current.width < 2 || current.height < 2) return
        if (current == lastSource) return
        lastSource = current
        onSourceSizeChanged(current)
    }

    private fun readSourceSize(): VideoSize {
        val metrics = DisplayMetrics()
        val display = displayManager?.getDisplay(Display.DEFAULT_DISPLAY) ?: return VideoSize(0, 0)
        @Suppress("DEPRECATION")
        display.getRealMetrics(metrics)
        return VideoSize(metrics.widthPixels, metrics.heightPixels)
    }

    /** 虚拟显示器的 dpi 只影响系统对镜像的缩放口径，取真实 dpi 让 1:1 时不缩放。 */
    private fun densityDpi(): Int {
        val metrics = DisplayMetrics()
        val display = displayManager?.getDisplay(Display.DEFAULT_DISPLAY) ?: return DisplayMetrics.DENSITY_DEFAULT
        @Suppress("DEPRECATION")
        display.getRealMetrics(metrics)
        return if (metrics.densityDpi > 0) metrics.densityDpi else DisplayMetrics.DENSITY_DEFAULT
    }

    private companion object {
        const val DISPLAY_NAME = "nycdesk-screen"
    }
}
