package com.nycdesk.app.view

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.view.View

import com.nycdesk.app.net.CursorChannel

/**
 * 本地合成本地光标的那一层（盖在视频面上，不吃触摸）。
 *
 * 为什么用 View 叠在 SurfaceView 上、而不是把指针画进解码输出：SurfaceView 的像素来自
 * MediaCodec，直接写那块缓冲等于自己解码后重绘 —— 那会把 60 fps 的硬解路径变成 CPU 路径。
 * 一个透明的普通 View 按每帧算出来的落点画一张 32×32 的位图，代价可以忽略。
 *
 * 为什么所有判断都在 [CursorChannel] 里、这一层只做绘制：几何/时序/缓存那三件事必须能被
 * JVM 单测覆盖（模拟器里画了几帧看不出来对不对），而"画在哪儿"是唯一必须摸 Canvas 的部分。
 */
class CursorOverlayView(context: Context) : View(context) {
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG)
    private var placement: CursorChannel.Placement? = null
    private var bitmap: Bitmap? = null
    private var bitmapShapeId: Long = 0L

    init {
        // 不吃触摸：输入面（InputPadView）在它上面，任何点击都必须穿透下去。
        isClickable = false
        isFocusable = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    /** 更新要画的光标；`null` = 这一帧不画（隐藏 / 几何不符 / 在画面外）。 */
    fun show(next: CursorChannel.Placement?) {
        placement = next
        if (next != null && next.shape.shapeId != bitmapShapeId) {
            bitmapShapeId = next.shape.shapeId
            bitmap = toBitmap(next)
        }
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val current = placement ?: return
        val image = bitmap ?: return
        // 热点已经在上游扣掉（placement.left/top 是位图左上角），这里只按目标矩形铺。
        val target = RectF(current.left, current.top, current.left + current.width, current.top + current.height)
        canvas.drawBitmap(image, null, target, paint)
    }

    /** BGRA（行优先，width*height*4）→ ARGB_8888 位图一次，之后按 shape_id 复用。 */
    private fun toBitmap(placement: CursorChannel.Placement): Bitmap? {
        val shape = placement.shape
        if (!shape.isValid()) return null
        val pixels = IntArray(shape.width * shape.height)
        for (index in pixels.indices) {
            val base = index * 4
            val b = shape.pixels[base].toInt() and 0xFF
            val g = shape.pixels[base + 1].toInt() and 0xFF
            val r = shape.pixels[base + 2].toInt() and 0xFF
            val a = shape.pixels[base + 3].toInt() and 0xFF
            pixels[index] = (a shl 24) or (r shl 16) or (g shl 8) or b
        }
        return Bitmap.createBitmap(pixels, shape.width, shape.height, Bitmap.Config.ARGB_8888)
    }
}
