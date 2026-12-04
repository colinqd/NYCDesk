package com.nycdesk.app.view

/**
 * 常驻入口条上那几枚入口的**排布数学**（纯 Kotlin，零 Android 依赖）。
 *
 * 为什么要单独一块：入口条的宽度会随状态变（「📁 文件」在有传输时变成「📁 文件 · 2」），
 * 而它是浮在画面上的 wrap_content 条 —— 一旦总宽超过屏幕，它被 `FloatingToolbar.place`
 * 夹到左边，右半截就出屏了。出屏的那枚按钮既点不到也看不见，而真机上排查这件事只能靠
 * 手指一点点试。所以宽度与不重叠必须能在 JVM 单测里按屏幕尺寸算出来。
 *
 * 三个不变量（都有单测）：
 *   1. **文件入口是一级可见的**：它在这一行里，不在任何可折叠容器里（NYCD-126 的教训：
 *      "先展开工具条 → 更多 → 面板"那一串折叠正是用户找不到入口的原因）；
 *   2. 任意两枚入口的矩形**互不相交**；
 *   3. 每一枚入口都**整块在屏内**（竖屏 1080×2400 / 横屏 2400×1080 各算一遍）。
 */
object ResidentBarLayout {
    const val ENTRY_KEYBOARD = "keyboard"
    const val ENTRY_INFO = "info"
    const val ENTRY_FILE = "file"

    /** 摄像头入口：Android 侧还没有这个功能，这里先留出它的位置（见 MainActivity 的说明）。 */
    const val ENTRY_CAMERA = "camera"

    /** 入口高度，与工具的 barButton 同高（MainActivity.TOOLBAR_BUTTON_DP）。 */
    const val ENTRY_HEIGHT_DP = 36

    /** 每枚入口的左右内边距之和（barButton 的 `setPadding(dp(7), …)` × 2）。 */
    const val ENTRY_PADDING_DP = 14

    /** 相邻两枚入口之间留的空隙：只靠内边距挨在一起，按下时很难说清点到的是哪一个。 */
    const val ENTRY_GAP_DP = 2

    /** 常驻条容器自身的左右内边距（buildKeyboardDock 的 `setPadding(dp(10), …)`）。 */
    const val DOCK_PADDING_DP = 10

    /**
     * 一个字符占多少宽度（dp）：11sp 字号下，全角/emoji 按 12 估，半角按 7 估。
     *
     * 这是**上界式估计**而不是精确测量：宁可算宽一点（于是判据更严格），也不要算窄了
     * 让「已经出屏」在单测里显示成"装得下"。
     */
    const val WIDE_CHAR_DP = 12
    const val NARROW_CHAR_DP = 7

    data class Entry(val id: String, val label: String)

    data class Slot(val id: String, val label: String, val left: Int, val right: Int) {
        fun overlaps(other: Slot): Boolean = left < other.right && other.left < right
    }

    /**
     * 这一行有哪些入口、依次是什么字。
     *
     * [cameraLabel] 传 null = 本端还没有摄像头入口。它一旦落地就应该出现在这里，
     * 而"与文件入口不重叠"由 [layout] 的同一段代码保证 —— 不是另一套排布。
     */
    fun entries(
        keyboardLabel: String,
        infoLabel: String,
        fileLabel: String,
        cameraLabel: String? = null,
    ): List<Entry> {
        val list = mutableListOf(
            Entry(ENTRY_KEYBOARD, keyboardLabel),
            Entry(ENTRY_INFO, infoLabel),
            Entry(ENTRY_FILE, fileLabel),
        )
        if (cameraLabel != null) list += Entry(ENTRY_CAMERA, cameraLabel)
        return list
    }

    /** 一枚入口的名义宽度：字宽之和 + 内边距。 */
    fun widthOf(entry: Entry): Int = ENTRY_PADDING_DP + entry.label.sumOf { widthOfChar(it) }

    private fun widthOfChar(ch: Char): Int =
        if (ch.code >= WIDE_THRESHOLD) WIDE_CHAR_DP else NARROW_CHAR_DP

    /** 整行宽度（含入口之间的空隙，不含容器内边距）。 */
    fun rowWidth(entries: List<Entry>): Int =
        if (entries.isEmpty()) 0 else entries.sumOf { widthOf(it) } + ENTRY_GAP_DP * (entries.size - 1)

    /** 从 [left] 起依次向右排；返回每枚入口的矩形。 */
    fun layout(entries: List<Entry>, left: Int = 0): List<Slot> {
        val slots = ArrayList<Slot>(entries.size)
        var x = left
        for ((index, entry) in entries.withIndex()) {
            if (index > 0) x += ENTRY_GAP_DP
            val width = widthOf(entry)
            slots += Slot(entry.id, entry.label, x, x + width)
            x += width
        }
        return slots
    }

    /**
     * 这一行放不放得进 [screenWidthDp]：容器内边距与两侧留白都要算进去。
     * 放不下时 UI 必须**减少入口**或改排布，而不是让右边那几枚悄悄出屏。
     */
    fun fits(entries: List<Entry>, screenWidthDp: Int, marginDp: Int): Boolean =
        rowWidth(entries) + 2 * DOCK_PADDING_DP + 2 * marginDp <= screenWidthDp

    /** 含全角/emoji 的码位阈值：中日韩、emoji 与各类符号都比半角宽。 */
    private const val WIDE_THRESHOLD = 0x1100
}
