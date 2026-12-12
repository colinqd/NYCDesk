package com.nycdesk.app.view

/**
 * 摄像头小窗的**可拖动**位移与夹取：纯数据、零 `android.*`，JVM 单测钉死。
 *
 * 用户 2026-12-12：「摄像头打开时的画面需要浮动，避免误触直接退出」。
 *
 * 改前小窗固定在右上角：[CameraPreviewLayout] 每次布局都按 stage 重算，用户挪不动它。
 * 于是它与桌面画面里正在操作的那一块重叠时，用户的每一次点击都在「点小窗（被它吃掉）」与
 * 「点到桌面（误操作）」之间赌 —— 而小窗又正好压在输入面之上，吃掉点击是它的职责，
 * 所以「误触」不是它坏了，是它不该待在那儿。
 *
 * 判据只有一条：**位移之后的矩形必须完整落在 stage 内**。这条不是客气话——那块面板没有
 * 别的地方可以拖回来，一旦拖出屏幕，用户就再也看不见自己的摄像头画面，也不知道是被拖走的。
 */
data class CameraDockOffset(val dx: Int, val dy: Int) {
    val isZero: Boolean get() = dx == 0 && dy == 0
}

object CameraDock {

    /**
     * 从手指位移算出小窗的新偏移，使最终矩形不越界。
     *
     * [baseLeft] / [baseTop] 是 [CameraPreviewLayout] 给出的默认位置；[panelWidth] /
     * [panelHeight] 是小窗尺寸；[stageWidth] / [stageHeight] 是可用区域。
     *
     * 返回值是「相对默认位置的偏移」，不是绝对坐标：默认位置会随转屏/改尺寸重算，而用户的
     * 拖动意愿（往左挪了一点）在转屏之后仍然成立。
     */
    fun clamp(
        offset: CameraDockOffset,
        baseLeft: Int,
        baseTop: Int,
        panelWidth: Int,
        panelHeight: Int,
        stageWidth: Int,
        stageHeight: Int,
    ): CameraDockOffset {
        if (panelWidth <= 0 || panelHeight <= 0 || stageWidth <= 0 || stageHeight <= 0) {
            return CameraDockOffset(0, 0)
        }
        // 小窗比可用区域还大：没有可拖的余地，回到默认位置（而不是让它一半在屏幕外）。
        if (panelWidth >= stageWidth || panelHeight >= stageHeight) {
            return CameraDockOffset(0, 0)
        }
        val rawLeft = baseLeft + offset.dx
        val rawTop = baseTop + offset.dy
        val maxLeft = stageWidth - panelWidth
        val maxTop = stageHeight - panelHeight
        val left = rawLeft.coerceIn(0, maxLeft)
        val top = rawTop.coerceIn(0, maxTop)
        return CameraDockOffset(left - baseLeft, top - baseTop)
    }

    /**
     * 手指位移是否已经够得上「拖动」而不是「点击」。
     *
     * 阈值取系统触摸斜距（由调用方传入）：比它小的一律当点击 —— 手指按下时必然有 1~3px
     * 抖动，按像素判会把每一次轻点都变成「拖动了一点点」。
     */
    fun isDrag(dx: Int, dy: Int, slop: Float): Boolean =
        dx * dx + dy * dy > slop * slop
}
