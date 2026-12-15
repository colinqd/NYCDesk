package com.nycdesk.app.view

import android.content.Context
import android.graphics.Color
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.view.Surface
import android.view.TextureView
import android.view.ViewGroup
import android.widget.FrameLayout

/**
 * 摄像头播放画布（NYCD-263）：一块 [TextureView]，外面套一层带底色的 [FrameLayout]。
 *
 * 为什么是 TextureView 而不是 SurfaceView：这块画布住在控制页的 `ScrollView`/卡片里，而
 * SurfaceView 的画面是自己的窗口图层 —— 它不参与 view 树的裁剪与合成。`.217` 上实测解码器
 * 已经 `inputFps=11 outputFps=11 renderFps=11`、屏幕上仍是纯黑（2026-12-14 09:52:30 的
 * `c2.mtk.avc.decoder [640*480]`），即帧渲染进了没人看得见的图层。TextureView 的画面在
 * view 树里，跟着滚动、裁剪与父容器的圆角走。
 *
 * 为什么底色在**父容器**上：`TextureView` 不接受背景 drawable —— `setBackgroundColor` 直接抛
 * `UnsupportedOperationException`（`TextureView.setBackgroundDrawable`）。2026-12-14 就是这么崩的：
 * 那句调用在 `onCreate → buildControlPage` 路径上，整个 App 起不来。底色与占位归这层容器，
 * TextureView 本体一律不碰背景（见 `CameraCanvasViewTest`）。
 */
class CameraCanvasView(
    context: Context,
    /** SurfaceTexture 可用：调用方决定这一刻该不该接流。 */
    private val onSurfaceAvailable: (Surface) -> Unit,
    /** SurfaceTexture 销毁：调用方按身份拆解码器，并放掉这一层 Surface 包装。 */
    private val onSurfaceGone: (Surface) -> Unit,
) : FrameLayout(context) {

    val textureView: TextureView = TextureView(context)

    /** 画布自己的 Surface（由 [TextureView] 的 SurfaceTexture 包出来的那个）。 */
    var surface: Surface? = null
        private set

    private var videoWidth = 0
    private var videoHeight = 0

    init {
        setBackgroundColor(Color.parseColor("#010409"))
        textureView.apply {
            layoutParams = LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            contentDescription = "摄像头预览"
        }
        textureView.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(st: SurfaceTexture, width: Int, height: Int) {
                val created = Surface(st)
                surface = created
                applyTransform()
                onSurfaceAvailable(created)
            }

            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) =
                applyTransform()

            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                surface?.let { current ->
                    onSurfaceGone(current)
                    current.release()
                }
                surface = null
                return true
            }

            override fun onSurfaceTextureUpdated(st: SurfaceTexture) = Unit
        }
        addView(textureView)
        // 窗口被拖动/缩放（pinch）后 TextureView 的尺寸会变，而 SurfaceTexture 的
        // onSurfaceTextureSizeChanged 只在 buffer 尺寸变时来 —— 光靠它会让 matrix 停在上一个
        // 尺寸上：画面按旧尺寸 fit 之后再被裁掉一块（用户 2026-12-15：放大后显示不全）。
        addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> applyTransform() }
    }

    /** 解码器报出真实画面尺寸：记下来并按它做 letterbox。 */
    fun applyVideoSize(width: Int, height: Int) {
        if (width <= 0 || height <= 0) return
        videoWidth = width
        videoHeight = height
        applyTransform()
    }

    /**
     * 按真实画面比把画面框进画布（留黑边，不拉伸）。
     *
     * 摄像头默认 640x480（4:3），而画布是宽扁的一条：直接铺满会把脸横着拉宽，而用户看摄像头
     * 就是为看「对方长什么样」，变形等于这条功能没交付。
     */
    fun applyTransform() {
        if (videoWidth <= 0 || videoHeight <= 0) return
        val viewWidth = textureView.width.toFloat()
        val viewHeight = textureView.height.toFloat()
        if (viewWidth <= 0f || viewHeight <= 0f) return
        val scale = minOf(viewWidth / videoWidth, viewHeight / videoHeight)
        val matrix = Matrix()
        matrix.setScale(scale, scale)
        matrix.postTranslate(
            (viewWidth - videoWidth * scale) / 2f,
            (viewHeight - videoHeight * scale) / 2f,
        )
        textureView.setTransform(matrix)
    }
}
