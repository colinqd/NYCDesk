package com.nycdesk.app.input

/**
 * 交互模式：把「同一个手势在同一模式下有两个含义」的歧义，从算法层挪到用户看得见的层。
 *
 * 起因（2026-11-28 用户设计稿）：双指在 1x 下要区分「平行滚」与「捏合缩放」，放大态还要
 * 区分「平移视口」——输入几乎一样，只能靠进度比去猜意图，猜错一次用户就受挫。
 * 模式让这件事变成**用户的选择**：鼠标模式和导航模式各自只有一种「双指拖动」含义，
 * 算法不再需要在两者之间仲裁。
 *
 * 默认 [MOUSE]：绝大多数人拿它当远程桌面用，点击/拖动/滚轮是主线。
 */
enum class InteractionMode(val label: String) {
    /** 鼠标模式：单指操作远端光标，双指恒滚轮，双指捏合缩放。 */
    MOUSE("鼠标"),

    /** 导航模式：单指/双指都平移本地视口，双指捏合缩放，不发任何鼠标事件。 */
    NAVIGATE("导航");

    /** 切换后的模式（只有一个按钮，长按/短按都是直接切）。 */
    fun toggled(): InteractionMode = if (this == MOUSE) NAVIGATE else MOUSE

    companion object {
        /** 从持久化字符串还原；非法值一律回到默认模式（配置坏了不该让 App 起不来）。 */
        fun parse(raw: String?): InteractionMode =
            entries.firstOrNull { it.name == raw } ?: MOUSE
    }
}

/**
 * 「模式 × 手势 → 动作」的判定表。
 *
 * 全部是纯函数：判定表是这一轮改动的**契约**，写在 View 或 Activity 里就只能靠真机点，
 * 放在这里才能用一张表把两模式 × 各手势逐格钉住（见 InteractionModeTest）。
 *
 * 三指在两模式下都是滚轮（[threeFingerWheels] 恒真）：它是**无歧义**的快捷通道，
 * 而导航模式下平移已经有单指与双指两条专用通道，再让三指也去平移只会让「三指=滚轮」
 * 这条心智模型失效。一致性由这一个函数集中声明，改的时候只有一处。
 */
object ModeRouting {
    /** 双指同向拖动是平移本地视口吗（导航模式）还是滚远端页面（鼠标模式）。 */
    fun twoFingerPansViewport(mode: InteractionMode): Boolean = mode == InteractionMode.NAVIGATE

    /** 单指拖动是平移本地视口吗（导航模式）还是移动远端光标（鼠标模式）。 */
    fun singleFingerPansViewport(mode: InteractionMode): Boolean = mode == InteractionMode.NAVIGATE

    /** 单指是否产生鼠标语义（光标 / 单击 / 双击 / 长按 / 按住拖动）。 */
    fun singleFingerEmitsPointer(mode: InteractionMode): Boolean = mode == InteractionMode.MOUSE

    /** 三指拖动是否换算滚轮：两模式都是。 */
    fun threeFingerWheels(mode: InteractionMode): Boolean = true

    /**
     * 光标顶到边缘时是否自动平移（鼠标模式专用）。
     *
     * 鼠标模式下双指恒滚轮，放大后没有别的手势能把视口挪到看不见的那半边 ——
     * 边缘跟随（阶段 2 已实现）就是鼠标模式下放大态可达性的前提，不能因为「它不是手势」被砍掉。
     * 导航模式下单指/双指都能直接平移，边缘跟随反而会和手指抢，所以关掉。
     */
    fun edgeAutoPan(mode: InteractionMode): Boolean = mode == InteractionMode.MOUSE

    /** 双击是否切换缩放：两模式都保留（它是本地几何，不发任何远端事件）。 */
    fun doubleTapZooms(mode: InteractionMode): Boolean = true

    /** 双击缩放时是否仍向远端补发那一下点按（导航模式明确不许误点远端）。 */
    fun doubleTapClicksRemote(mode: InteractionMode): Boolean = singleFingerEmitsPointer(mode)
}
