package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 修饰键的**一次性**语义与 Win（Meta）位（用户 2026-12-12：「键盘输入还是没有办法输出组合键」）。
 *
 * 为什么这两件事必须钉死在纯 Kotlin 里：它们都不报错。锁存没松开的表现是「后面打的字全变成
 * 快捷键」，Meta 位漏掉的表现是「Win+R 只弹出开始菜单」—— 两种都只能靠人反复试才看得出来。
 */
class ModifierStrokeTest {

    @Test
    fun `一次击键之后锁存自动松开`() {
        val state = ModifierState()
        state.toggle(ScanCodes.LEFT_CTRL)
        assertEquals("点一下 Ctrl 之后是带修饰的", ModifierState.MOD_CTRL, state.mask)

        state.releaseAfterStroke()

        assertEquals("击键用掉之后必须松开：否则后面每个字都变成快捷键", 0, state.mask)
        assertTrue(state.lockedScanCodes.isEmpty())
    }

    @Test
    fun `Win 有自己的位且能锁存`() {
        val state = ModifierState()
        state.toggle(ScanCodes.LEFT_WIN)
        assertEquals(
            "Win 必须映射到协议的 kInputModifierMeta(0x0008)，错一位就会当成 Ctrl",
            ModifierState.MOD_META,
            state.mask,
        )
    }

    @Test
    fun `Win 与 Ctrl 同时锁存时位掩码相加`() {
        val state = ModifierState()
        state.toggle(ScanCodes.LEFT_WIN)
        state.toggle(ScanCodes.LEFT_CTRL)
        assertEquals(
            ModifierState.MOD_CTRL or ModifierState.MOD_META,
            state.mask,
        )
    }

    @Test
    fun `展开顺序固定为 Ctrl Alt Shift Win`() {
        val state = ModifierState()
        state.toggle(ScanCodes.LEFT_WIN)
        state.toggle(ScanCodes.LEFT_SHIFT)
        state.toggle(ScanCodes.LEFT_ALT)
        state.toggle(ScanCodes.LEFT_CTRL)
        assertEquals(
            listOf(
                ScanCodes.LEFT_CTRL,
                ScanCodes.LEFT_ALT,
                ScanCodes.LEFT_SHIFT,
                ScanCodes.LEFT_WIN,
            ),
            state.lockedScanCodes.toList(),
        )
    }

    @Test
    fun `Win 组合键会真的发一对 Win 按下抬起`() {
        val state = ModifierState()
        state.toggle(ScanCodes.LEFT_WIN)
        val actions = TextDiffPlanner.strokeActions(
            ScanCodes.forChar('r')!!.first,
            state.lockedScanCodes,
            needsShift = ScanCodes.forChar('r')!!.second,
        )
        assertEquals("Win r：Win down、r down、r up、Win up", 4, actions.size)
        assertEquals(ScanCodes.LEFT_WIN, actions.first().scanCode)
        assertTrue(actions.first().down)
        assertEquals(
            ModifierState.MOD_META,
            actions.first().modifiers,
        )
        assertEquals("最后一条是 Win up 且掩码已清零", 0, actions.last().modifiers)
        assertFalse(actions.last().down)
    }

    @Test
    fun `再点一次开关仍然能手动释放`() {
        val state = ModifierState()
        assertTrue(state.toggle(ScanCodes.LEFT_CTRL))
        assertFalse("再点一次应当释放", state.toggle(ScanCodes.LEFT_CTRL))
        assertEquals(0, state.mask)
    }
}
