package com.nycdesk.app.input

/**
 * 鼠标移动事件的合并队列（NYCD-158 第 4 条）：**只保留最新坐标**，且不阻塞按键/滚轮/键盘。
 *
 * 为什么要有它（用户原话：「延迟太高 鼠标延迟更高 无法使用」）：手机 5G ↔ 家宽经中继时
 * 一个来回 894 ms。手指每动一下产生一个 `MouseMove`，如果每一帧都单独排队、单独等一个
 * 来回，队列只会越滚越长 —— 用户看到的是「光标追着手指跑，停下之后还要再走一两秒」。
 * 而**中间那些坐标没有任何价值**：被控端最终只按最后一条定位。
 *
 * 所以规则只有三条：
 *  1. 连续的移动帧合并成一条（后到的覆盖先到的），队列里**最多一条待发移动**；
 *  2. 任何非移动帧（按下/抬起/拖拽结束/滚轮/键盘）**插入时先让移动让路**（由调用方
 *     `drain` 后再发），所以顺序不会被合并破坏 —— 拖拽期间的定位帧一条都不会少；
 *  3. 发不出去时（写队列满）**保留**这条移动，下一次 drain 再试；它本来就只是"最新位置"，
 *     重试不会产生第二条。
 *
 * 这一层不碰 socket、不碰 Android API，所以能在单测里把「1000 个事件」直接摆成数据。
 */
class InputCoalescer {
    /** 待发的移动帧（null = 没有）。只有一条，这就是「队列长度有界」。 */
    private var pendingMove: String? = null

    /** 累计被合并掉（覆盖）的移动帧数，用于诊断：它不是错误，只是省下来的往返。 */
    var mergedMoves: Long = 0L
        private set

    /** 累计真正交出去（被发送方接受）的移动帧数。 */
    var sentMoves: Long = 0L
        private set

    /** 累计被主动丢弃的待发移动帧数（目前只有一种来源：双击第二下的手抖，见下）。 */
    var discardedMoves: Long = 0L
        private set

    /** 当前待发条数（0 或 1）：断言「有界」用的就是这个数。 */
    val pendingCount: Int
        get() = if (pendingMove == null) 0 else 1

    /** 待发的那一条（测试与诊断用；null = 没有）。 */
    fun peek(): String? = pendingMove

    /**
     * 收一条移动帧。已有待发的那条会被**覆盖**（后到的坐标更新）。
     * 覆盖不是丢弃：被覆盖的那条从来没被发出去过，也没有任何一帧"迟到"。
     */
    fun submitMove(frame: String) {
        if (pendingMove != null) {
            mergedMoves++
        }
        pendingMove = frame
    }

    /**
     * 试发：`accept` 返回 true 表示发送方收下了，返回 false（写队列满等）时**保留**待发的移动，
     * 下一次再试。返回值 = 这一次是否发出去了一条。
     */
    fun drain(accept: (String) -> Boolean): Boolean {
        val frame = pendingMove ?: return false
        if (!accept(frame)) {
            return false
        }
        pendingMove = null
        sentMoves++
        return true
    }

    /** 任何非移动帧入队前调用：先把移动交出去，保证「按下/抬起」不会越过它前面的定位帧。 */
    fun flush(accept: (String) -> Boolean) {
        drain(accept)
    }

    /**
     * 主动丢弃待发的移动帧（双击第二下专用，DESK-05）：那一段"移动"是两次按下之间的
     * 手抖，发出去就把光标挪离第一次按下的位置，Windows 的双击判定随之失效 ——
     * 双击语义要的就是「光标停在第一下的确切位置上连按两次」。
     */
    fun discardPendingMove() {
        if (pendingMove != null) {
            pendingMove = null
            discardedMoves++
        }
    }
}
