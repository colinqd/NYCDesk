package com.nycdesk.app.input

/**
 * 中缝滚轮箭头的**按住节奏**：点一下正好一格，按住 [HOLD_DELAY_MS] 之后按 [REPEAT_PERIOD_MS]
 * 的周期继续出格，松手立刻停。
 *
 * 为什么是「给定按住时长 → 一共该出几格」的纯函数，而不是一个在定时器里自增的计数器：
 * 定时器在真机上会被掉帧、GC、主线程繁忙拉长，于是「同一段按住行为」在单测里与在设备上
 * 出格数不同 —— 那样这个手感就永远没法被钉住。写成累计值之后，调度方（[com.nycdesk.app.view.MousePanelView]）
 * 每一跳都问一次「到现在为止一共该出几格」，补齐差额即可；掉帧只影响出格**时刻**，
 * 不影响**总数**，单测直接断言总数。
 *
 * 为什么先 [HOLD_DELAY_MS] 才开始重复：300ms 覆盖了「点一下」的全部正常按压时长（安卓默认
 * 长按判定是 500ms，这里更短是因为滚轮多出几格无害，而少一格用户会觉得「点了没反应」）。
 * 周期取 110ms ≈ 每秒 9 格：低于 8 格长按翻页太慢，高于 10 格内容会「飞」过用户想停的地方。
 */
object WheelRepeat {
    /** 按住多久之后才开始重复出格（ms）。 */
    const val HOLD_DELAY_MS: Long = 300L

    /** 重复出格的周期（ms）：110ms ≈ 每秒 9.09 格。 */
    const val REPEAT_PERIOD_MS: Long = 110L

    /**
     * 给定「这枚箭头被按住多久了」，一共应该已经出了几格。
     *
     * 0ms 就已经出第一格：点一下（按下即松）必须是一格，不能等 300ms 才理人。
     * 负数/异常时长同样按「一下」处理 —— 单调时钟不会倒流，但别让越界输入把界面弄崩。
     */
    fun notchesHeld(heldMs: Long): Int {
        if (heldMs < HOLD_DELAY_MS) return 1
        return 2 + ((heldMs - HOLD_DELAY_MS) / REPEAT_PERIOD_MS).toInt()
    }

    /**
     * 第 [emitted] 格之后，下一格应该落在按住后的第几毫秒（配合调度方的「按住起点」使用）。
     *
     * 用绝对时刻而不是「上一跳 + 周期」：累加延迟会让 300ms 之后的节奏越来越慢，
     * 而用户感知的是绝对节奏。
     */
    fun nextNotchAtMs(emitted: Int): Long {
        if (emitted <= 1) return HOLD_DELAY_MS
        return HOLD_DELAY_MS + (emitted - 1).toLong() * REPEAT_PERIOD_MS
    }
}
