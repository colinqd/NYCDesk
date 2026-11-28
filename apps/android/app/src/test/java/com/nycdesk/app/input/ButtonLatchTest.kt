package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 鼠标按键锁存状态机的单测。
 *
 * 为什么要有这么一个纯 Kotlin 的类：锁存键的**正确性全在顺序上**——
 * 「先松开左键、再按下中键」「断开时先发 up 再清状态」「不许出现两个键同时被锁」，
 * 这些在真机上只能靠观察远端表现反推，而它们又都是能在 JVM 里逐步驱动的事实。
 * Activity 只负责把这里算出的 [ButtonChange] 按序发出去，不再自己维护布尔。
 */
class ButtonLatchTest {

    private val left = TouchGestureTracker.BUTTON_LEFT
    private val middle = TouchGestureTracker.BUTTON_MIDDLE
    private val right = TouchGestureTracker.BUTTON_RIGHT

    private fun changes(vararg items: Pair<String, Boolean>) = items.map { ButtonChange(it.first, it.second) }

    // ---------- 单键开合 ----------

    @Test
    fun toggleMiddle_pressesThenReleases() {
        val latch = ButtonLatch()
        assertNull("初始没有任何键被锁", latch.held)

        assertEquals("按下立刻发 down", changes(middle to true), latch.toggle(middle))
        assertEquals(middle, latch.held)

        assertEquals("再按一次发 up", changes(middle to false), latch.toggle(middle))
        assertNull(latch.held)
    }

    @Test
    fun toggleIsIdempotentAcrossCalls_stateMatchesWire() {
        val latch = ButtonLatch()
        // 连按两次：一个 down 一个 up，键位计数必须配平。
        val all = latch.toggle(middle) + latch.toggle(middle)
        assertEquals(changes(middle to true, middle to false), all)
        assertNull(latch.held)
    }

    // ---------- 互斥：同一时刻只有一个键被锁 ----------

    @Test
    fun enablingMiddle_releasesLeftFirst() {
        val latch = ButtonLatch()
        latch.toggle(left)

        assertEquals(
            "开中键锁存必须先松开左键（顺序不能反）",
            changes(left to false, middle to true),
            latch.toggle(middle),
        )
        assertEquals(middle, latch.held)
        assertFalse("左键此刻不许还是「按住」", latch.isHeld(left))
    }

    @Test
    fun enablingLeft_releasesMiddleFirst() {
        val latch = ButtonLatch()
        latch.toggle(middle)

        assertEquals(changes(middle to false, left to true), latch.toggle(left))
        assertEquals(left, latch.held)
    }

    /** 三个键两两互斥：面板上的左/中/右与工具条上的两个锁存键共用这一条规则。 */
    @Test
    fun everyButtonExcludesEveryOther() {
        val buttons = listOf(left, middle, right)
        for (from in buttons) {
            for (to in buttons) {
                if (from == to) continue
                val latch = ButtonLatch()
                latch.toggle(from)
                val wire = latch.toggle(to)
                assertEquals("$from → $to 必须是一松一按", 2, wire.size)
                assertEquals(from, wire[0].button)
                assertFalse("$from 必须先松开", wire[0].down)
                assertEquals(to, wire[1].button)
                assertTrue("$to 随后按下", wire[1].down)
                assertEquals(to, latch.held)
            }
        }
    }

    /**
     * 任意一串操作之后，线上收到的 down/up 必须逐键配平，且任一时刻至多一个键处于按下态。
     *
     * 这条不变量是「不许出现两个键同时被锁」与「断开时不许漏 up」的共同母句：
     * 只要它能对任意序列成立，漏 up 与双锁都不可能悄悄发生。
     */
    @Test
    fun wireAlwaysBalancesAndNeverHoldsTwoButtons() {
        val latch = ButtonLatch()
        val down = mutableSetOf<String>()
        val downCount = mutableMapOf<String, Int>()
        val upCount = mutableMapOf<String, Int>()
        fun apply(list: List<ButtonChange>) {
            for (change in list) {
                if (change.down) {
                    assertTrue("一个键按下时另一个还按着：${down} + ${change.button}", down.isEmpty())
                    down += change.button
                    downCount[change.button] = (downCount[change.button] ?: 0) + 1
                } else {
                    assertTrue("松开的键本来就没按下：${change.button}", down.remove(change.button))
                    upCount[change.button] = (upCount[change.button] ?: 0) + 1
                }
            }
            assertEquals("状态机与线上按键集合必须一致", down.toSet(), setOfNotNull(latch.held))
        }
        val sequence = listOf(middle, middle, left, middle, right, right, left, middle, right)
        for (button in sequence) apply(latch.toggle(button))
        // 收尾走一次「切后台/断开」那条路：它必须把最后一个键放掉。
        apply(latch.release())
        assertEquals("收尾时线上必须一个键都不剩", emptySet<String>(), down)
        for (button in listOf(left, middle, right)) {
            assertEquals(
                "down/up 必须配平：$button",
                downCount[button] ?: 0,
                upCount[button] ?: 0,
            )
        }
    }

    // ---------- 安全释放 ----------

    @Test
    fun release_sendsUpOnceThenNothing() {
        val latch = ButtonLatch()
        latch.toggle(middle)

        assertEquals(changes(middle to false), latch.release())
        assertNull(latch.held)
        assertEquals("已经没人按着了，再释放不许重复发 up", emptyList<ButtonChange>(), latch.release())
    }

    /**
     * 释放路径是**幂等**的：断开、切后台、进导航、销毁会接连调用它，
     * 只有第一次有东西可发。漏了这一步，远端就会有一个键永远按着。
     */
    @Test
    fun releaseTwiceForEveryButton_sendsExactlyOneUp() {
        for (button in listOf(left, middle, right)) {
            val latch = ButtonLatch()
            latch.toggle(button)
            val wire = latch.release() + latch.release()
            assertEquals(changes(button to false), wire)
        }
    }

    /** 没锁任何键时释放什么都不发（尤其是**不许**凭空发 up）。 */
    @Test
    fun releaseWithoutLatchSendsNothing() {
        assertEquals(emptyList<ButtonChange>(), ButtonLatch().release())
    }

    // ---------- 工具条与面板共享同一份状态 ----------

    /**
     * 工具条锁存键与面板按钮是两个界面，但读的是**同一个** `held`：
     * 任一面切换之后，另一面的「是否高亮」必须同时变，不许各记一份布尔。
     */
    @Test
    fun toolbarAndPanelReadTheSameState() {
        val latch = ButtonLatch()

        fun surfaces(): Pair<Boolean, Boolean> =
            MouseButtons.toolbarVisual(middle, latch.held).latched to
                MouseButtons.panelVisual(middle, latch.held).latched

        assertEquals("初始两面都不亮", false to false, surfaces())
        latch.toggle(middle)
        assertEquals("锁上之后两面一起亮", true to true, surfaces())
        latch.toggle(middle)
        assertEquals("松开之后两面一起灭", false to false, surfaces())

        // 经面板锁右键、经工具条改成中键：两面在每一步都必须一致。
        latch.toggle(right)
        assertTrue(MouseButtons.panelVisual(right, latch.held).latched)
        assertFalse("工具条那两颗（左/中）此刻都不该亮", MouseButtons.toolbarVisual(middle, latch.held).latched)
        latch.toggle(middle)
        assertEquals(true to true, surfaces())
        assertFalse("右键被互斥规则释放了", MouseButtons.panelVisual(right, latch.held).latched)
    }

    /** 面板那一行「当前哪些键按下」由同一份状态生成，不是另存的一份文案。 */
    @Test
    fun statusLineReportsExactlyTheHeldButton() {
        val latch = ButtonLatch()
        assertEquals("当前没有按键被锁", MouseButtons.statusLine(latch.held))
        latch.toggle(middle)
        assertEquals("当前按下：中键", MouseButtons.statusLine(latch.held))
        latch.toggle(left)
        assertEquals("当前按下：左键", MouseButtons.statusLine(latch.held))
        latch.release()
        assertEquals("当前没有按键被锁", MouseButtons.statusLine(latch.held))
    }

    /** 工具条文案必须随状态变化：只靠文字也要能看出「按住了」。 */
    @Test
    fun toolbarLabelChangesWithState() {
        assertFalse(MouseButtons.toolbarVisual(middle, null).latched)
        assertTrue(MouseButtons.toolbarVisual(middle, middle).latched)
        assertTrue(
            "按下态与松开态的文案必须不同（否则文字永远写着「按住」）",
            MouseButtons.toolbarVisual(middle, null).label != MouseButtons.toolbarVisual(middle, middle).label,
        )
        assertTrue(
            "面板按钮的底字始终是键名，靠高亮表达状态",
            MouseButtons.panelVisual(middle, null).label == MouseButtons.panelVisual(middle, middle).label,
        )
    }
}
