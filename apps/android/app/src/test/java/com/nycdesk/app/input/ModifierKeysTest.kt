package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * F44：Ctrl/Alt 粘滞修饰键。
 *
 * 三组验收组合（Ctrl+A / Ctrl+C / Alt+Tab）逐条断言扫描码序列：修饰键按固定顺序
 * down → 字符键 → 字符键 up → 修饰键逆序 up。序列错位在真机上只表现为「组合键不
 * 生效、单键却正常」，这种错法既不会崩也不会报错，单测是唯一能便宜抓住它的地方。
 *
 * 字符扫描码用字面量（0x1E=a、0x2E=c、0x0F=Tab），因为这里被测的是**顺序**；
 * 表本身对不对由扫描码门禁（三端一致性）负责，不在这份测试里重复断言。
 */
class ModifierKeysTest {

    private fun sequence(actions: List<TextDiffPlanner.Action>): List<String> =
        actions.filterIsInstance<TextDiffPlanner.Action.Key>().map {
            "${it.scanCode}/${if (it.down) "down" else "up"}"
        }

    private fun masks(actions: List<TextDiffPlanner.Action>): List<Int> =
        actions.filterIsInstance<TextDiffPlanner.Action.Key>().map { it.modifiers }

    private val ctrl = ScanCodes.LEFT_CTRL
    private val alt = ScanCodes.LEFT_ALT
    private val shift = ScanCodes.LEFT_SHIFT

    // ---------- 三组验收组合 ----------

    @Test
    fun `Ctrl+A 全选：Ctrl down 在前、A 夹在中间、Ctrl up 在最后`() {
        val actions = TextDiffPlanner.plan("", "a", setOf(ctrl))
        assertEquals(
            listOf("$ctrl/down", "30/down", "30/up", "$ctrl/up"),
            sequence(actions),
        )
    }

    @Test
    fun `Ctrl+C 复制：序列与 Ctrl+A 同构，字符码不同`() {
        val actions = TextDiffPlanner.plan("", "c", setOf(ctrl))
        assertEquals(
            listOf("$ctrl/down", "46/down", "46/up", "$ctrl/up"),
            sequence(actions),
        )
    }

    @Test
    fun `Alt+Tab 切换窗口：Alt 锁存时 Tab 走同一条展开`() {
        val actions = TextDiffPlanner.strokeActions(ScanCodes.TAB, setOf(alt))
        assertEquals(
            listOf("$alt/down", "15/down", "15/up", "$alt/up"),
            sequence(actions),
        )
    }

    // ---------- 多修饰键的顺序 ----------

    @Test
    fun `多修饰键按 Ctrl-Alt-Shift 固定顺序 down、逆序 up`() {
        // 传入顺序故意打乱（Alt 在 Ctrl 前），展开必须回到固定顺序。
        val actions = TextDiffPlanner.plan("", "a", setOf(alt, ctrl))
        assertEquals(
            listOf(
                "$ctrl/down",
                "$alt/down",
                "30/down",
                "30/up",
                "$alt/up",
                "$ctrl/up",
            ),
            sequence(actions),
        )
    }

    @Test
    fun `锁存 Ctrl 时大写字符仍然补 Shift，且 Shift 在 Ctrl 之后`() {
        val actions = TextDiffPlanner.plan("", "A", setOf(ctrl))
        assertEquals(
            listOf(
                "$ctrl/down",
                "$shift/down",
                "30/down",
                "30/up",
                "$shift/up",
                "$ctrl/up",
            ),
            sequence(actions),
        )
    }

    @Test
    fun `每条按键声明的修饰键位掩码与当时的按下集合一致`() {
        val actions = TextDiffPlanner.plan("", "a", setOf(ctrl, alt))
        assertEquals(
            listOf(
                ModifierState.MOD_CTRL,
                ModifierState.MOD_CTRL or ModifierState.MOD_ALT,
                ModifierState.MOD_CTRL or ModifierState.MOD_ALT,
                ModifierState.MOD_CTRL or ModifierState.MOD_ALT,
                ModifierState.MOD_CTRL,
                0,
            ),
            masks(actions),
        )
    }

    // ---------- 特殊键与锁存状态共用一条展开 ----------

    @Test
    fun `Ctrl 锁存时 Esc 也是 Ctrl+Esc`() {
        val actions = TextDiffPlanner.strokeActions(ScanCodes.ESCAPE, setOf(ctrl))
        assertEquals(
            listOf("$ctrl/down", "1/down", "1/up", "$ctrl/up"),
            sequence(actions),
        )
    }

    @Test
    fun `没有锁存修饰键时展开与旧行为逐字节一致`() {
        assertEquals(listOf("30/down", "30/up"), sequence(TextDiffPlanner.plan("", "a")))
    }

    // ---------- 锁存状态机 ----------

    @Test
    fun `按一下锁存、再按一下释放`() {
        val state = ModifierState()
        assertFalse(state.isLocked(ctrl))
        assertTrue(state.toggle(ctrl))
        assertTrue(state.isLocked(ctrl))
        assertFalse(state.toggle(ctrl))
        assertFalse(state.isLocked(ctrl))
        assertEquals(0, state.mask)
    }

    @Test
    fun `锁存集合按固定顺序暴露，与按下先后无关`() {
        val state = ModifierState()
        state.toggle(alt)
        state.toggle(ctrl)
        assertEquals(listOf(ctrl, alt), state.lockedScanCodes.toList())
        assertEquals(ModifierState.MOD_CTRL or ModifierState.MOD_ALT, state.mask)
    }

    @Test
    fun `断开连接时清空锁存`() {
        val state = ModifierState()
        state.toggle(ctrl)
        state.toggle(alt)
        state.releaseAll()
        assertTrue(state.lockedScanCodes.isEmpty())
        assertEquals(0, state.mask)
    }
}
