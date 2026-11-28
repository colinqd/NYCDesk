package com.nycdesk.app.view

import java.util.Locale

/**
 * 会话方向偏好的纯状态机：**谁说了算**（系统 / App 强制 / 钉住当前）。
 *
 * 为什么要 App 自己管这件事：用户机器上 `accelerometer_rotation=0`（系统自动旋转是关的），
 * 于是 App 老老实实跟着系统走 = 横竖屏永远不跟随，而他要的是「在 App 里也能转」。
 * `setRequestedOrientation` 是唯一能在系统 LAB 关闭时仍然把 Activity 转过去的开关 ——
 * 它覆盖的是系统策略，不是绕过它：解锁回到 [OrientationChoice.AUTO] 之后，
 * 转屏又完全交回系统。
 *
 * 为什么拆成「循环选择」+「锁定」两个自由度而不是一个 n 态枚举：
 *  * 「旋转」回答的是**转到哪**（自动 / 横 / 竖），按一下就换一个目标；
 *  * 「锁定」回答的是**还让不让它自己动**，钉住的是**此刻**这个方向，与目标无关。
 * 合成一个枚举会出现「锁定自动」这种说不清的态；两维的语义可以直接摆在按钮上
 * （`旋转·自动` / `已锁定`），用户一眼能看出当前规则。
 *
 * 纯 Kotlin、零 `android.*` 依赖：`ActivityInfo` 常量到 [RequestedOrientation] 的映射放在
 * MainActivity 那一层，这样「循环顺序」「锁定取哪一极」这些会被用户按出来的规则可以 JVM 单测。
 */
enum class OrientationChoice(val label: String) {
    /** 跟系统走（系统自动旋转关着就保持当前方向）。 */
    AUTO("自动"),
    LANDSCAPE("横屏"),
    PORTRAIT("竖屏"),
    ;

    /** 「旋转」按钮的循环顺序：自动 → 横屏 → 竖屏 → 自动。 */
    fun next(): OrientationChoice = when (this) {
        AUTO -> LANDSCAPE
        LANDSCAPE -> PORTRAIT
        PORTRAIT -> AUTO
    }
}

/** 屏幕此刻的方向。只区分两极：解释「锁定当前」只需要知道是竖是横。 */
enum class ScreenDirection { PORTRAIT, LANDSCAPE }

/** 要交给 `Activity.setRequestedOrientation` 的期望值（映射成 ActivityInfo 常量由调用方做）。 */
enum class RequestedOrientation { UNSPECIFIED, LANDSCAPE, PORTRAIT }

/** 方向偏好的两个自由度 + 落盘/文案，见 [OrientationChoice] 的类注释。 */
data class OrientationState(
    val choice: OrientationChoice = OrientationChoice.AUTO,
    val locked: Boolean = false,
) {
    /**
     * 点「旋转」：换一个目标，同时**解除锁定**。
     *
     * 解除锁定是有意的：锁定态下按旋转，用户的意图明确是「我要转过去」，
     * 而「转过去又要被钉住」只是猜测。按钮上的 `已锁定` 会跟着变回 `锁定`，
     * 状态与按钮一致，不会出现「按了没反应但状态没变」。
     */
    fun rotate(): OrientationState = OrientationState(choice.next(), locked = false)

    /** 点「锁定」：把此刻的方向钉住 / 解除钉住（解除后回到 [choice] 这条规则）。 */
    fun toggleLock(): OrientationState = copy(locked = !locked)

    /**
     * 交给系统的期望方向。
     *
     * 锁定时请求**当前这一极**而不是 `SCREEN_ORIENTATION_LOCKED`：后者只是「保持当前」，
     * 一旦系统在别的时机重算（例如从后台回来）就可能又转回去；显式请求 PORTRAIT/LANDSCAPE
     * 在 MIUI 这类 ROM 上也更可靠。
     */
    fun requested(current: ScreenDirection): RequestedOrientation = when {
        locked -> directionOf(current)
        else -> when (choice) {
            OrientationChoice.AUTO -> RequestedOrientation.UNSPECIFIED
            OrientationChoice.LANDSCAPE -> RequestedOrientation.LANDSCAPE
            OrientationChoice.PORTRAIT -> RequestedOrientation.PORTRAIT
        }
    }

    /** 「旋转」按钮上的文案：既是动作也算当前规则（`旋转·自动`）。 */
    val rotateLabel: String get() = "旋转·${choice.label}"

    /**
     * 「锁定」按钮上的文案：锁着的时候把**锁定到哪一极**写出来（`锁定·横`）。
     *
     * 为什么要带方向：只写「已锁定」的话，用户看不出「锁的是横还是竖」，
     * 而转屏之后那一极会变 —— 按钮上少一个字段，他就会以为按钮坏了。
     */
    fun lockLabel(current: ScreenDirection): String =
        if (locked) {
            "锁定·" + if (current == ScreenDirection.LANDSCAPE) "横" else "竖"
        } else {
            "锁定"
        }

    /** 落盘成一行可读字符串；坏值在读回时逐段回落（与 [ToolbarAnchor] 同一套容错口径）。 */
    fun encode(): String =
        choice.name.lowercase(Locale.US) + "," + if (locked) "1" else "0"

    companion object {
        private fun directionOf(direction: ScreenDirection): RequestedOrientation =
            if (direction == ScreenDirection.LANDSCAPE) {
                RequestedOrientation.LANDSCAPE
            } else {
                RequestedOrientation.PORTRAIT
            }

        fun decode(raw: String?): OrientationState {
            if (raw.isNullOrBlank()) return OrientationState()
            val parts = raw.split(',')
            val head = parts.getOrNull(0)?.trim()?.lowercase(Locale.US)
            val choice = OrientationChoice.values().firstOrNull {
                it.label == head || it.name.lowercase(Locale.US) == head
            } ?: OrientationChoice.AUTO
            val tail = parts.getOrNull(1)?.trim()?.lowercase(Locale.US)
            return OrientationState(choice, locked = tail == "1" || tail == "true")
        }
    }
}
