package com.nycdesk.app.net

import org.junit.Assert.*
import org.junit.Test

/**
 * 直连身份的三条边界（NYCD-163 任务书第 2 条）。
 *
 * 与信令侧的关键差别**在处置**，不在判定：无记录 → 必须让用户看指纹；一致 → 直接连；
 * 不一致 → 拒绝，**没有「继续」这个出口**。最后一条是这张表存在的理由：
 * 一个「继续」按钮会把 TOFU 降级成「一次点击的说服自己」。
 *
 * 造红：把 [DirectPin.decide] 的 CHANGED 分支改成返回 `Match`，`异 pin 拒绝` 一条立刻红；
 * 把 FIRST_USE 改成 `Match`，「首次必须确认」红。
 */
class DirectPinTest {

    private val a = "a".repeat(64)
    private val b = "b".repeat(64)

    @Test
    fun `无记录是首次，一致是通过，不一致是拒绝`() {
        assertTrue(DirectPin.decide(null, a) is DirectPin.Verdict.FirstUse)
        assertTrue(DirectPin.decide(a, a.uppercase()) is DirectPin.Verdict.Match)
        val changed = DirectPin.decide(a, b) as DirectPin.Verdict.Changed
        assertEquals(a, changed.known)
        assertEquals(b, changed.presented)
    }

    @Test
    fun `指纹前 8 组、每组 4 位，变化两边的指纹都给人看`() {
        val pin = "0123456789abcdef".repeat(4)
        assertEquals("0123:4567:89ab:cdef:0123:4567:89ab:cdef", DirectPin.fingerprint(pin))
        val changed = DirectPin.decide(a, b) as DirectPin.Verdict.Changed
        assertEquals("aaaa:aaaa:aaaa:aaaa:aaaa:aaaa:aaaa:aaaa", changed.knownFingerprint)
        assertEquals("bbbb:bbbb:bbbb:bbbb:bbbb:bbbb:bbbb:bbbb", changed.presentedFingerprint)
        // 短输入不补整组：补出来的位数会让两台不同的机器看起来有相同的尾巴。
        assertEquals("abcd:ef", DirectPin.fingerprint("abcdef"))
    }

    @Test
    fun `首次确认文案写清以后变了就拒绝`() {
        val text = DirectPin.firstUseMessage("192.168.1.10:7812", "0123:4567")
        assertTrue(text, text.contains("192.168.1.10:7812"))
        assertTrue(text, text.contains("0123:4567"))
        assertTrue("必须预告下一次会怎样：$text", text.contains("拒绝连接"))
        assertTrue("清除入口要指到真实那一处：$text", text.contains(DirectPinStore.CLEAR_ENTRY))
        assertFalse("「详情」卡已经不存在了：$text", text.contains("详情"))
    }

    @Test
    fun `pin 变化文案不给继续按钮这条路`() {
        val text = DirectPin.changedMessage("192.168.1.10:7812", DirectPin.decide(a, b) as DirectPin.Verdict.Changed)
        assertTrue(text, text.contains("变了"))
        assertTrue(text, text.contains("已拒绝"))
        assertTrue("要给出唯一的出路：$text", text.contains("清除"))
        assertTrue("清除入口要指到真实那一处：$text", text.contains(DirectPinStore.CLEAR_ENTRY))
        assertFalse("「详情」卡已经不存在了：$text", text.contains("详情"))
        assertFalse("不许出现「继续连接」：$text", text.contains("继续"))
    }
}
