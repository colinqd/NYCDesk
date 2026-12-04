package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * 「输入框里的 pin 是用户手填的吗」这条判定的验收（见 [PinField]）。
 *
 * 造红的办法（2026-12-04，NYCD-144 实测）：把 [PinField.typed] 退回成"框里有内容就算手填"
 * （也就是会话 pin 框当时的行为），`与预填值相同` 两条立刻变红。这条断言不是在测一个
 * 语法细节，它守的是「旧地址/旧被控端的 pin 不许冒充用户对这台服务器的指令」。
 */
class PinFieldTest {

    private val oldHostPin = "c4086715" + "0".repeat(56)

    @Test
    fun `空框等于没填`() {
        assertNull(PinField.typed("", null))
        assertNull(PinField.typed("   ", oldHostPin))
        assertNull(PinField.typed(null, oldHostPin))
    }

    @Test
    fun `与预填值相同等于没填`() {
        // 这一条就是"换被控端/换手机后仍然连不上"的那一格：框里这个值是应用自己填的
        // （配置层预填，或上次连接沿用下来的 auto 值），没有人对它做过判断。
        assertNull(PinField.typed(oldHostPin, oldHostPin))
        assertNull(PinField.typed("  $oldHostPin  ", oldHostPin))
    }

    @Test
    fun `用户手敲的值算手填`() {
        val typed = "b4dda2d562468a1ef4bace50bd49b6cc7d7bcafc5aa009c22d6512cd683d5d9f"
        assertEquals(typed, PinField.typed(typed, oldHostPin))
        assertEquals(typed, PinField.typed("  $typed ", oldHostPin))
        // 没有任何预填来源时，框里有内容只能是用户敲的。
        assertEquals(typed, PinField.typed(typed, null))
    }
}
