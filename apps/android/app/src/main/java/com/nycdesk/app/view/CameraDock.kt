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

/**
 * 一次布局里的固定量：[baseLeft] / [baseTop] 是默认位置（[CameraPreviewLayout] 给的），
 * 其余是小窗与可用区域的尺寸。打包成一个对象是为了让 [CameraDock.clamp] 只收两个参数 ——
 * 六个裸 Int 摆在一起时，把 panelWidth 与 stageWidth 写反了编译器不会吭声。
 */
data class CameraDockFrame(
    val baseLeft: Int,
    val baseTop: Int,
    val panelWidth: Int,
    val panelHeight: Int,
    val stageWidth: Int,
    val stageHeight: Int,
) {
    /** 小窗与 stage 都量出来了，并且小窗**严格**小于 stage —— 只有这样才有可拖的余地。 */
    val draggable: Boolean
        get() {
            if (panelWidth <= 0 || panelHeight <= 0) return false
            if (stageWidth <= 0 || stageHeight <= 0) return false
            return panelWidth < stageWidth && panelHeight < stageHeight
        }
}

object CameraDock {

    /**
     * 从手指位移算出小窗的新偏移，使最终矩形不越界。
     *
     * 返回值是「相对默认位置的偏移」，不是绝对坐标：默认位置会随转屏/改尺寸重算，而用户的
     * 拖动意愿（往左挪了一点）在转屏之后仍然成立。
     *
     * 不可拖的情况（stage 还没测量、或小窗比 stage 还大）返回零位移：此时硬做夹取，`maxLeft`
     * 会是负数，面板反而被推到屏幕外。
     */
    fun clamp(offset: CameraDockOffset, frame: CameraDockFrame): CameraDockOffset {
        if (!frame.draggable) return CameraDockOffset(0, 0)
        val left = (frame.baseLeft + offset.dx).coerceIn(0, frame.stageWidth - frame.panelWidth)
        val top = (frame.baseTop + offset.dy).coerceIn(0, frame.stageHeight - frame.panelHeight)
        return CameraDockOffset(left - frame.baseLeft, top - frame.baseTop)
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
