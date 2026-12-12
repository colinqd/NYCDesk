package com.nycdesk.app.input

/**
 * 粘滞修饰键（Ctrl/Alt）的锁存状态，纯 Kotlin，零 `android.*` 依赖。
 *
 * # 为什么 Android 侧要自己存一份，而不是像桌面端那样一直按住
 *
 * 桌面端（`apps/desktop_ui/lib/src/input/input_pad_state.dart`）锁存后把修饰键**按住不放**，
 * 由 `Input.modifiers` 位掩码声明当前状态。Android 侧没有物理键盘，锁存期间随时可能断线、
 * 切后台、被系统回收 —— 真按住不放的话，一次断线就会在远端留下一个卡死的 Ctrl。
 *
 * 所以这里只存「锁存了哪些修饰键」，每次击键由 [TextDiffPlanner.strokeActions] 现场展开成
 * `down → 键 → up`，击键结束就抬干净。锁存语义（按一下锁存、再按一下释放）与桌面端一致，
 * 差别只在注入方式：远端看到的永远是成对的按下/抬起，不会留下按住的修饰键。
 *
 * # 位定义
 *
 * [MOD_CTRL] / [MOD_ALT] / [MOD_SHIFT] 与 `native/common/include/nycdesk/input/input_pipeline.hpp`
 * 的 `kInputModifier*` 同值。协议里 `modifiers` 是 u16 位掩码，值错一个位远端就会把 Ctrl
 * 当成 Alt —— 这类错不会报错，只会让快捷键失灵，所以必须照抄原生侧的值。
 */
class ModifierState {
    private val locked = LinkedHashSet<Int>()

    /** 当前锁存的扫描码，按固定顺序（Ctrl → Alt → Shift）暴露，与按下先后无关。 */
    val lockedScanCodes: Set<Int>
        get() = MODIFIER_ORDER.filter { it in locked }.toSet()

    /** 协议 `modifiers` 位掩码，用于告诉远端「这次击键带着哪些修饰键」。 */
    val mask: Int
        get() = maskOf(locked)

    fun isLocked(scanCode: Int): Boolean = scanCode in locked

    /** 按一下锁存、再按一下释放；返回切换后的状态。 */
    fun toggle(scanCode: Int): Boolean {
        if (locked.remove(scanCode)) return false
        locked.add(scanCode)
        return true
    }

    /**
     * 断线/退出时清空锁存。
     *
     * 锁存状态跨会话残留的话，下一个被控端会莫名其妙收到带 Ctrl 的按键 —— 用户看不出
     * 原因，只会觉得「键盘坏了」。
     */
    fun releaseAll() {
        locked.clear()
    }

    /**
     * 一次击键之后把锁存**自动松开**（用户 2026-12-12：「键盘输入还是没有办法输出组合键」）。
     *
     * 改前是「点了 Ctrl 就一直按着」：敲完 Ctrl+C 之后 Ctrl 仍然锁存，接着打的每个字都成了
     * 快捷键（Ctrl+E 打开搜索、Ctrl+A 全选），用户看到的是「组合键发不出来、键盘乱跳」。
     * ToDesk / AnyDesk 这类工具的做法是**一次性修饰**：点一下 Ctrl，下一次击键带上它，然后
     * 自己松开 —— 想连按就再点一次，比「点了没反应、忘了松」少一个坑。
     */
    fun releaseAfterStroke() = locked.clear()

    companion object {
        const val MOD_CTRL: Int = 0x0001
        const val MOD_ALT: Int = 0x0002
        const val MOD_SHIFT: Int = 0x0004

        /** Win（Super）：协议 `kInputModifierMeta`。缺这一位时 Win+R / Win+E 这类组合永远发不出去。 */
        const val MOD_META: Int = 0x0008

        /**
         * 固定发送顺序。先 Ctrl 后 Alt 再 Shift 是 Windows 上的习惯顺序，也是桌面端
         * `input_pad_state.dart` 的展开顺序；两端顺序不一致会让同一组组合键在两端行为不同。
         */
        val MODIFIER_ORDER: List<Int> = listOf(
            ScanCodes.LEFT_CTRL,
            ScanCodes.LEFT_ALT,
            ScanCodes.LEFT_SHIFT,
            ScanCodes.LEFT_WIN,
        )

        fun bitFor(scanCode: Int): Int = when (scanCode) {
            ScanCodes.LEFT_CTRL -> MOD_CTRL
            ScanCodes.LEFT_ALT -> MOD_ALT
            ScanCodes.LEFT_SHIFT -> MOD_SHIFT
            ScanCodes.LEFT_WIN -> MOD_META
            else -> 0
        }

        fun maskOf(scanCodes: Set<Int>): Int = scanCodes.fold(0) { acc, scanCode -> acc or bitFor(scanCode) }

        /** 把任意顺序的集合整理成固定发送顺序。 */
        fun ordered(scanCodes: Set<Int>): List<Int> = MODIFIER_ORDER.filter { it in scanCodes }
    }
}
