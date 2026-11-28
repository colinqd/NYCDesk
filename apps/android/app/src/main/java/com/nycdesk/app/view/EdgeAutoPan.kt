package com.nycdesk.app.view

import kotlin.math.abs

/**
 * 放大态的**边缘自动平移**：光标推进可见区四周的窄带时，视口跟着往外让。
 *
 * 为什么需要它：放大到 2x 之后画面只有一小块可见，要看到边缘的内容得用双指去平移视口 ——
 * 而用户手上的动作往往只是「把光标往那边推」。光标顶到边就不动了（远端光标也会在远端屏幕边上
 * 卡住），于是「看得见的边缘」和「光标能去的地方」脱节。这里让视口替光标把画面送过去。
 *
 * 三条边界条件（都与手势平移互斥）：
 *   * 只在**单指**移动光标时生效（双指平移期间判定器根本不上报指尖位置）；
 *   * 手指**按住不动也继续推** —— 这正是「顶到边之后还要往那边走」的唯一办法：
 *     推力的重算必须按指尖**当前**位置逐帧做，不能只在指尖上报时算一次（真机实测：
 *     只在 onTrack 里算的那一版，每按住一次只走 300px，而 4x 竖屏要走满 3240px）；
 *   * 推到画面边界由 [RemoteViewport.applyPan] 的夹取自认停下，不需要额外判断。
 *     停下之后循环不注销：指尖位置一变（onTrack）就重新排帧，不必抬手重来。
 *
 * 纯数学、零 `android.*`：给定「光标在哪、视口多大」，算出「该往哪推、推多快」。
 */
object EdgeAutoPan {
    /**
     * 边缘带占可视区的比例（两侧各 15%）。
     *
     * 15% 是「手指自然伸到画面边上」的量级：再宽一点，正常移动光标就会一直带着画面飘；
     * 再窄一点，用户得把手指压到屏幕物理边缘才触发。
     */
    const val BAND_FRACTION: Float = 0.15f

    /**
     * 最深处的平移速度（dp/s）：600dp/s ≈ 每秒走过视口的 4 成。
     *
     * 再快就跟不上「我看着这一行、光标往前推」的节奏；再慢则用户以为没反应。
     */
    const val MAX_SPEED_DP_PER_SEC: Float = 600f

    /** 可见区矩形（控件像素）：内容矩形与控件矩形的交集。 */
    data class Box(val left: Float, val top: Float, val width: Float, val height: Float) {
        val isEmpty: Boolean get() = width <= 0f || height <= 0f
    }

    /**
     * 可见区 = 内容矩形 ∩ 控件矩形。
     *
     * 为什么不是直接用控件矩形：放大后内容会把控件铺满，但 1x 时上下有黑边、
     * 内容也只占中间那块 —— 那时「可见区的边」是**内容的边**，不是屏幕的边。
     * 按屏幕算会让手指在黑边里就开始推画面（黑边后面没有内容可看）。
     * 反过来，放大后内容超出控件时，可见区的边就是**控件的边**（画面顶到屏幕边上）。
     */
    fun visibleBox(
        boxWidth: Float,
        boxHeight: Float,
        contentLeft: Float,
        contentTop: Float,
        contentWidth: Float,
        contentHeight: Float,
    ): Box {
        val left = maxOf(0f, contentLeft)
        val top = maxOf(0f, contentTop)
        val right = minOf(boxWidth, contentLeft + contentWidth)
        val bottom = minOf(boxHeight, contentTop + contentHeight)
        return Box(left, top, right - left, bottom - top)
    }

    /** 可见区里的边缘推力：把控件坐标挪进可见区坐标再算。 */
    fun pushIn(x: Float, y: Float, box: Box): Push =
        if (box.isEmpty) Push() else push(x - box.left, y - box.top, box.width, box.height)

    /** 每轴 [-1,1] 的推力：正 = 向右/向下推，0 = 不在带子里。 */
    data class Push(val x: Float = 0f, val y: Float = 0f) {
        val active: Boolean get() = x != 0f || y != 0f
    }

    /**
     * 光标在 (x, y)、视口 (boxWidth × boxHeight) 时，该往哪推、推多快。
     *
     * 深度是**线性**的：在带子内边界为 0，在画面边缘为 1（有人把手指压出画面则夹到 1）。
     * 两轴各自独立：贴着底边往右下角推，就是斜着平移，与双指平移的手感一致。
     */
    fun push(x: Float, y: Float, boxWidth: Float, boxHeight: Float): Push =
        Push(pushAxis(x, boxWidth), pushAxis(y, boxHeight))

    /** 每帧该平移多少像素（方向与推力同号）。[pxPerDp] 由调用方用 density 给。 */
    fun perFrame(push: Push, dtMs: Long, pxPerDp: Float): Pair<Float, Float> {
        if (!push.active || dtMs <= 0L || pxPerDp <= 0f) return 0f to 0f
        val seconds = dtMs / 1000f
        val speed = MAX_SPEED_DP_PER_SEC * pxPerDp * seconds
        return push.x * speed to push.y * speed
    }

    /**
     * 推力 → [RemoteViewport.applyPan] 的入参（控件像素）。
     *
     * **符号在这里反转，别「顺手统一」掉** —— 这是整条路上唯一的一处语义反转：
     *   * [Push] 说的是「**视口**该往哪边走」：顶右边 = 视口往右走，于是看见更右边的内容；
     *   * `applyPan` 的口径是「**内容**跟着手指走」：dx > 0 = 内容右移 = 视口左移。
     * 两者正好相反。2026-11-28 真机按同号喂进去，结果是「手指顶右边，左边的内容被送过来」：
     * 4x 竖屏下 pan 被推到 +777（slack 1620），远端光标反而从 59.7% 被挤到 52.3%，
     * 右边那 3/4 桌面怎么推都够不到（用户报的「只能拖到一边边界」）。
     */
    fun panStep(push: Push, dtMs: Long, pxPerDp: Float): Pair<Float, Float> {
        val (dx, dy) = perFrame(push, dtMs, pxPerDp)
        return -dx to -dy
    }

    private fun pushAxis(position: Float, size: Float): Float {
        if (size <= 0f || !position.isFinite()) return 0f
        val band = size * BAND_FRACTION
        if (band <= 0f) return 0f
        return when {
            position < band -> -((band - position) / band).coerceIn(0f, 1f)
            position > size - band -> ((position - (size - band)) / band).coerceIn(0f, 1f)
            else -> 0f
        }
    }

    /** 两点之间是否「在往外推」：用于「手指停住就停」的判据（留在带子里但不动不算推）。 */
    fun isOutward(push: Push, dx: Float, dy: Float): Boolean =
        (push.x != 0f && dx * push.x > 0f) || (push.y != 0f && dy * push.y > 0f) ||
            // 手指几乎不动、但确实在带子里往里顶：一帧内的抖动方向不可信，交给调用方的超时判断。
            (push.active && abs(dx) < 1f && abs(dy) < 1f)
}
