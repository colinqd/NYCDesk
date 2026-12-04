package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 底栏的**归类**（用户 2026-12-04 的原话是「重建按键的归类与布局」）。
 *
 * 这些判据在真机上只能靠肉眼数按钮，而「槽位超过 6 个就会在 360dp 宽的竖屏上被推出屏幕」
 * 「键盘与文件被塞进抽屉」这类错误，功能代码全对、用户还是点不到。所以归类本身要能算：
 * 槽位有几个、顺序是什么、哪几个必须一级、低频动作收在哪一组。
 */
class SessionDockTest {

    private fun slots(camera: Boolean = false) = SessionDock.slots("1.00x", camera)

    @Test
    fun `槽位不超过 6 个且顺序固定`() {
        val list = slots()
        assertTrue("槽位数 ${list.size} 超过上限 ${SessionDock.SLOT_MAX}", list.size <= SessionDock.SLOT_MAX)
        assertEquals(
            "槽位顺序就是用户的位置记忆，不许随状态跳：" + list.map { it.id },
            listOf(
                SessionDock.KEYBOARD,
                SessionDock.FILE,
                SessionDock.MOUSE,
                SessionDock.VIEW,
                SessionDock.DETAIL,
                SessionDock.MORE,
            ),
            list.map { it.id },
        )
    }

    @Test
    fun `键盘与文件是一级入口`() {
        val ids = slots().map { it.id }
        for (id in SessionDock.LEVEL_ONE) {
            assertTrue("$id 必须在一级（底栏槽位）里", ids.contains(id))
        }
        assertTrue(SessionDock.LEVEL_ONE.contains(SessionDock.KEYBOARD))
        assertTrue(SessionDock.LEVEL_ONE.contains(SessionDock.FILE))
        // 一级入口不许同时出现在抽屉里（否则「一级」这个说法就没有意义了）。
        val rows = SessionDock.rows().map { it.id }
        for (id in SessionDock.LEVEL_ONE) {
            assertFalse("$id 是一级入口，不该再在抽屉里出现一份", rows.contains(id))
        }
    }

    @Test
    fun `摄像头入口落地后替换画面槽，槽位仍然是 6 个`() {
        val withCamera = slots(camera = true)
        assertTrue("加了摄像头也不能超过 ${SessionDock.SLOT_MAX} 个", withCamera.size <= SessionDock.SLOT_MAX)
        assertTrue("摄像头入口必须在底栏上", withCamera.any { it.id == SessionDock.CAMERA })
        assertFalse(
            "摄像头与「画面」都是显示类：替换而不是追加，否则 360dp 竖屏放不下",
            withCamera.any { it.id == SessionDock.VIEW },
        )
        // 键盘与文件的位置不受影响：加入新入口不该让常用项搬家。
        assertEquals(SessionDock.KEYBOARD, withCamera[0].id)
        assertEquals(SessionDock.FILE, withCamera[1].id)
    }

    @Test
    fun `每枚槽位都有图标、短标签与可读的完整描述`() {
        for (slot in slots()) {
            assertTrue("${slot.id} 的标签不能为空（图标下面要有一行字）", slot.label.isNotBlank())
            assertTrue("${slot.id} 缺少 contentDescription", slot.description.isNotBlank())
            assertTrue("${slot.id} 的描述必须说清点它会发生什么", slot.description.length >= 8)
            assertTrue("${slot.id} 的分组必须是已知分组", knownGroups().contains(slot.group))
        }
        assertEquals("槽位 id 不许重复", slots().size, slots().map { it.id }.toSet().size)
        // 「画面」槽的小字是当前倍数：它同时是读数，所以必须跟着传进来的倍数走。
        val view = slots().single { it.id == SessionDock.VIEW }
        assertEquals("1.00x", view.label)
        assertTrue("描述里也要有当前倍数", view.description.contains("1.00x"))
        assertNotEquals(
            "倍数变了，小字与描述都要跟着变",
            view.label,
            SessionDock.slots("1.40x").single { it.id == SessionDock.VIEW }.label,
        )
    }

    @Test
    fun `既有功能一个都不许丢——抽屉里逐项都在`() {
        // 这张表就是「改前那些散在各处的入口」到「现在住在哪」的对照：少一行，就是丢了一个功能。
        val expected = setOf(
            SessionDock.ROW_DISCONNECT,
            SessionDock.ROW_FIT,
            SessionDock.ROW_ACTUAL,
            SessionDock.ROW_ZOOM_IN,
            SessionDock.ROW_ZOOM_OUT,
            SessionDock.ROW_DIAG,
            SessionDock.ROW_ROTATE,
            SessionDock.ROW_LOCK,
            SessionDock.ROW_LATCH_LEFT,
            SessionDock.ROW_LATCH_MIDDLE,
            SessionDock.ROW_MODE,
            SessionDock.ROW_LOCK_SCREEN,
            SessionDock.ROW_PRIVACY,
            SessionDock.ROW_UNLOCK,
            SessionDock.ROW_UNLOCK_SERVICE,
            SessionDock.ROW_SENSITIVITY,
        )
        val actual = SessionDock.rows().map { it.id }.toSet()
        assertEquals("抽屉里的行必须与这张清单逐项相等", expected, actual)
    }

    @Test
    fun `抽屉按分组排好序，断开连接单独一行且排在最前面`() {
        val rows = SessionDock.rows()
        val order = rows.map { SessionDock.GROUP_ORDER.indexOf(it.group) }
        assertEquals("分组必须按 GROUP_ORDER 升序", order.sorted(), order)
        assertTrue("每行的分组都必须在 GROUP_ORDER 里", order.none { it < 0 })

        val danger = rows.filter { it.danger }
        assertEquals("危险动作只能有一个（多了就不叫「危险」了）", 1, danger.size)
        assertEquals(SessionDock.ROW_DISCONNECT, danger[0].id)
        assertEquals("断开连接要排在整张抽屉的最上面", rows[0].id, SessionDock.ROW_DISCONNECT)
        assertEquals(SessionDock.GROUP_SYSTEM, rows[0].group)
    }

    @Test
    fun `每一行都有说明，且两两不重复`() {
        val rows = SessionDock.rows()
        assertEquals("行 id 不许重复", rows.size, rows.map { it.id }.toSet().size)
        for (row in rows) {
            assertTrue("${row.id} 缺少 contentDescription", row.description.isNotBlank())
            assertTrue("${row.id} 的说明要能读：${row.description}", row.description.length >= 8)
        }
        assertEquals("两行的说明不许一模一样（不然读屏分不出点的是哪个）", rows.size, rows.map { it.description }.toSet().size)
    }

    @Test
    fun `装不下的时候判据会红——它不是永远为真`() {
        // 反向证据：把上限调到 5，上面那条「≤ 6」仍然成立，而这条新开的口径必须当场变红。
        // 也就是说「≤ SLOT_MAX」不是在数一个常量，而是在数真的槽位表。
        assertFalse(
            "六个槽位确实超过 5：这证明比较的两边都是真实数据",
            slots().size <= 5,
        )
        assertTrue(slots().size > SessionDock.LEVEL_ONE.size)
    }

    private fun knownGroups(): Set<String> = setOf(
        SessionDock.GROUP_INPUT,
        SessionDock.GROUP_VIEW,
        SessionDock.GROUP_TRANSFER,
        SessionDock.GROUP_INFO,
        SessionDock.GROUP_SYSTEM,
        SessionDock.GROUP_REMOTE,
        SessionDock.GROUP_PREF,
    )
}
