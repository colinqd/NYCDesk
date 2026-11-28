package com.nycdesk.app.input

/**
 * 一次按键状态变化：要发到远端的那一帧（button 取协议 MouseButton 口径，down = 按/抬）。
 *
 * 为什么要把「状态变化」和「发帧」分开：锁存键的正确性全在**顺序**上（先松开左键再按下中键），
 * 而顺序只有在状态机里才说得清。Activity 拿着这个列表按序发出去，不再自己维护布尔。
 */
data class ButtonChange(val button: String, val down: Boolean)

/**
 * 鼠标按键锁存状态机：**同一时刻只有一个键被锁住**，工具条与浮动面板共用这一份。
 *
 * 为什么必须互斥：远端同时按住两个键不是任何用户想要的状态（左键 + 中键的语义组合是
 * 应用自定义的，绝大多数程序只会读到「在拖拽」）。而且这类状态一旦漏发 up，用户会看到
 * 「一点就变成拖」却找不到原因，只能重启会话。所以「开一个先关另一个」写进状态机，
 * 不留在界面上靠调用方自觉。
 *
 * 为什么没有「同时按住多个」的模型：[ButtonLatch.toggle] 每次都先把当前键松开再按新的。
 * 面板上「当前哪些键处于按下状态」那一行因此永远只有 0 或 1 项；它读的是状态，
 * 所以措辞不必跟着实现收窄。
 */
class ButtonLatch {
    /** 当前被锁住的键（"Left"/"Middle"/"Right"），null = 没有。**唯一真相**。 */
    var held: String? = null
        private set

    fun isHeld(button: String): Boolean = held == button

    /**
     * 点一下某个键：没锁 → 锁上（别的键先松开），已锁 → 松开。返回**按序**要发的帧。
     */
    fun toggle(button: String): List<ButtonChange> {
        val current = held
        if (current == button) {
            held = null
            return listOf(ButtonChange(button, false))
        }
        held = button
        if (current == null) return listOf(ButtonChange(button, true))
        // 互斥：先松开再按下。反过来的话远端会短暂处于「两个键都按住」。
        return listOf(ButtonChange(current, false), ButtonChange(button, true))
    }

    /**
     * 全部释放（断开 / 切后台 / 进导航模式 / 页面销毁）。幂等：已经没有键被锁时返回空。
     *
     * 幂等是刻意要的：这些收尾路径会接连调用它，漏一次 up 就会在远端留下一个永远按着的键。
     */
    fun release(): List<ButtonChange> {
        val current = held ?: return emptyList()
        held = null
        return listOf(ButtonChange(current, false))
    }
}

/**
 * 工具条锁存键与浮动面板按钮共用的**展示口径**。
 *
 * 两个界面上都有一份「左键/中键/右键」的显示，若各自记一个布尔，就会出现
 * 「面板说按住了、工具条说松开了」这种自相矛盾。这里把「某键此刻亮不亮」收敛成
 * 一个只读投影：两边都只传 [ButtonLatch.held]，没有第二份状态可存。
 */
object MouseButtons {
    const val LEFT: String = TouchGestureTracker.BUTTON_LEFT
    const val MIDDLE: String = TouchGestureTracker.BUTTON_MIDDLE
    const val RIGHT: String = TouchGestureTracker.BUTTON_RIGHT

    /** 面板与工具条按钮上共用的键名。 */
    private val SHORT_LABELS = mapOf(LEFT to "左键", MIDDLE to "中键", RIGHT to "右键")

    /** 某个界面元素此刻该显示什么。 */
    data class Visual(val label: String, val latched: Boolean)

    fun shortLabel(button: String): String = SHORT_LABELS[button] ?: button

    /**
     * 工具条那两颗锁存键：文字本身就带状态（工具条按钮小，高亮之外还要读得出来），
     * 面板按钮的底字始终是键名，状态只靠底色——
     * 面板上的键名要用来认「点哪个」，跟着状态变会让人每次都得重新读一遍。
     */
    fun toolbarVisual(button: String, held: String?): Visual {
        val name = shortLabel(button)
        val latched = held == button
        return Visual(if (latched) "${name}按住中" else "按住$name", latched)
    }

    fun panelVisual(button: String, held: String?): Visual =
        Visual(shortLabel(button), held == button)

    /** 面板底部那一行：当前到底按住了什么。 */
    fun statusLine(held: String?): String =
        held?.let { "当前按下：${shortLabel(it)}" } ?: "当前没有按键被锁"
}
