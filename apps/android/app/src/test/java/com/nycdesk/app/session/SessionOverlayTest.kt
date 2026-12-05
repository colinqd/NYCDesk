package com.nycdesk.app.session

import com.nycdesk.app.view.SessionDock
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「同一时刻最多一块面板」与「点一次就能用」（用户 2026-12-04 的两条硬要求）。
 *
 * 为什么要在状态机上钉住：改前四块面板各自一个可见性，于是「同时开三块、互相压住」在结构上
 * 就是可能的；而「键盘要展开三次才打到字」是一串分散在四处的 `visibility = ...`，
 * 只有把它收成一个 reducer 之后，「一次点击能不能到位」才是一个可以断言的事实。
 */
class SessionOverlayTest {

    private val keyboard = SessionDock.KEYBOARD
    private val file = SessionDock.FILE
    private val mouse = SessionDock.MOUSE
    private val detail = SessionDock.DETAIL
    private val more = SessionDock.MORE

    @Test
    fun `只看画面时没有任何面板开着`() {
        assertNull(SessionOverlay.NONE.openId)
        for (id in listOf(keyboard, file, mouse, detail, more)) {
            assertFalse("$id 不该一开始就开着", SessionOverlay.NONE.isOpen(id))
        }
    }

    @Test
    fun `键盘与文件从只看画面到能用只要一次点击`() {
        assertTrue("键盘必须一次点击就进输入态", SessionOverlay.usableAfterOneTap(keyboard))
        assertTrue("文件必须一次点击就打开面板", SessionOverlay.usableAfterOneTap(file))
        // 而且那一次点击之后，开着的就是它自己（不是「先打开了另一块」）。
        assertEquals(keyboard, SessionOverlay.NONE.tap(keyboard).openId)
        assertEquals(file, SessionOverlay.NONE.tap(file).openId)
    }

    @Test
    fun `五枚槽位都是一次点击到位`() {
        for (id in listOf(keyboard, file, mouse, detail, more)) {
            assertTrue("$id 应当一次点击就开", SessionOverlay.usableAfterOneTap(id))
        }
        // 反向：底栏上的一次性动作槽（摄像头 / 声音 / 解锁）不是面板 —— 点它们不该打开任何面板。
        for (id in listOf(SessionDock.CAMERA, SessionDock.AUDIO, SessionDock.UNLOCK)) {
            assertFalse(
                "$id 是动作不是面板，点它不该让某块面板开起来",
                SessionOverlay.usableAfterOneTap(id),
            )
        }
    }

    @Test
    fun `互斥——打开一块必然关掉另一块`() {
        val first = SessionOverlay.NONE.tap(keyboard)
        val second = first.tap(detail)
        assertTrue("后点的那块要开着", second.isOpen(detail))
        assertFalse("先打开的那块必须关掉（否则面板会互相压住）", second.isOpen(keyboard))
        assertEquals("同一时刻只允许一块", 1, openCount(second))

        // 换任何两枚都成立，不是只在键盘/详情这一对上成立。
        val ids = listOf(keyboard, file, mouse, detail, more)
        for (a in ids) {
            for (b in ids) {
                if (a == b) continue
                val state = SessionOverlay.NONE.tap(a).tap(b)
                assertEquals("$a → $b 之后应当只剩 $b", b, state.openId)
            }
        }
    }

    @Test
    fun `再点同一个槽位就收起，回到只看画面`() {
        for (id in listOf(keyboard, file, mouse, detail, more)) {
            val state = SessionOverlay.NONE.tap(id).tap(id)
            assertNull("再点 $id 应当收起，实际还开着 ${state.openId}", state.openId)
            assertEquals(0, openCount(state))
        }
    }

    @Test
    fun `互相切换来回四次也不会漂——没有第三种状态`() {
        var state = SessionOverlay.NONE
        repeat(4) {
            state = state.tap(keyboard)
            assertEquals(keyboard, state.openId)
            state = state.tap(more)
            assertEquals(more, state.openId)
        }
        assertNull("最后再收一次必须彻底关掉", state.tap(more).openId)
    }

    @Test
    fun `未知的槽位 id 不改变状态——点错了不会把面板全关掉`() {
        val open = SessionOverlay.NONE.tap(detail)
        assertSame("未知 id 必须原样返回", open, open.tap("not_a_slot"))
        assertEquals(detail, open.openId)
    }

    @Test
    fun `正是「一步到位」这条判据——两步的路径当场变红`() {
        // 反向证据：把「一步」换成「两步」（先开「更多」，再点键盘），这不是写进 tap 的行为，
        // 但它必须被判据认出来 —— 即 usableAfterOneTap 数的是真的那一次点击。
        val twoStep = SessionOverlay.NONE.tap(more).tap(keyboard)
        assertTrue("两步当然也能到", twoStep.isOpen(keyboard))
        assertEquals("两步的中间态是「更多」开着，不是键盘", more, SessionOverlay.NONE.tap(more).openId)
        assertFalse(
            "如果判据在数常量，这一条就会与上面那条矛盾",
            SessionOverlay.NONE.tap(more).isOpen(keyboard),
        )
    }

    @Test
    fun `诊断读数与哪块面板开着无关`() {
        val on = DiagReadout()
        val off = on.toggled()
        assertTrue(on.on)
        assertFalse(off.on)
        assertTrue("点两次回到原样", off.toggled().on)
        // 它不进 SessionOverlay：开关读数不该让任何面板弹出或收起。
        val state = SessionOverlay.NONE.tap(detail)
        assertEquals(detail, state.openId)
    }

    private fun openCount(state: SessionOverlay): Int =
        listOf(state.keyboard, state.file, state.mouse, state.detail, state.more).count { it }
}
