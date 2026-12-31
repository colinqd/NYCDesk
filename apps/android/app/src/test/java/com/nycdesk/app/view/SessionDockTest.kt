package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test

/**
 * 底栏的**归类**（用户 2026-12-04 的原话是「重建按键的归类与布局」，2026-12-05 又改了一次）。
 *
 * 这些判据在真机上只能靠肉眼数按钮，而「槽位超过上限就会在 360dp 宽的竖屏上被推出屏幕」
 * 「详情还留在底栏上」「解锁按钮其实没接真值」这类错误，功能代码全对、用户还是点不到或用不了。
 * 所以归类本身要能算：槽位有几个、顺序是什么、哪几个必须一级、低频动作收在哪一组。
 *
 * 2026-12-05 的三条改动（NYCD-156，用户原话逐条落地）：
 *   1. 底栏可以随意拖动 —— 手势在 MainActivity，几何在 [FloatingToolbar]，这里钉的是
 *      「拖动不改归类」：槽位表与拖动状态无关；
 *   2. 「详情」不再占底栏，改成「远程解锁」占它那一格，「详情」进「更多」抽屉；
 *   3. 整体缩小一档之后塞进「声音」「摄像头」两枚开关，槽位仍然是 7 枚（360dp 下每枚 ≥48dp）。
 *
 * 2026-12-12（COL-279，用户原话「远控画面工具条中的摄像头、文件传输、声音按钮和功能可以清除」）：
 * 这三条通道已经住在「会话控制页」（连上之后的落地页）上，画面层底栏再放一份就是两处入口、
 * 两套状态。底栏因此回到 4 枚：键盘 / 鼠标 / 解锁 / 更多。
 */
class SessionDockTest {

    private fun slots(unlock: String = "解锁") = SessionDock.slots(unlock)

    @Test
    fun `槽位放得下且顺序固定`() {
        val list = slots()
        assertTrue(
            "槽位数超过上限就放不下 360dp 竖屏（每枚 48dp 是下限）",
            list.size <= SessionDock.SLOT_MAX,
        )
        // 2026-12-16 用户定的 7 槽工具条：键盘 / 鼠标 / 解锁 / 截图 / 录像 / 锁屏 / 更多。
        assertEquals("当前布局是 7 枚：键盘 / 鼠标 / 解锁 / 截图 / 录像 / 锁屏 / 更多", 7, list.size)
        assertEquals(
            "槽位顺序就是用户的位置记忆，不许随状态跳：" + list.map { it.id },
            listOf(
                SessionDock.KEYBOARD,
                SessionDock.MOUSE,
                SessionDock.UNLOCK,
                SessionDock.SCREENSHOT,
                SessionDock.RECORD,
                SessionDock.LOCK_SCREEN,
                SessionDock.MORE,
            ),
            list.map { it.id },
        )
    }

    @Test
    fun `详情不在底栏上，远程解锁占它那一格`() {
        val ids = slots().map { it.id }
        assertFalse("「详情」必须离开底栏（用户要求：详情放到更多菜单里）", ids.contains(SessionDock.DETAIL))
        assertTrue("「远程解锁」必须是一级入口（用户要求：详情按钮改为远程解锁按钮）", ids.contains(SessionDock.UNLOCK))
        // 「更多」永远是最后一枚：尾部动作（断开/详情入口）位置记忆不动；7 槽之后
        // 解锁与更多之间隔了截图/录像/锁屏，不再紧挨。
        assertEquals(
            "「更多」必须是最后一枚 —— 断开入口的位置记忆不许漂移",
            SessionDock.MORE,
            ids.last(),
        )
        // 详情抽屉本身还在（只是入口换了地方），所以它的槽位 id 还必须是「更多」抽屉里的一行。
        assertTrue(
            "「详情」必须能在「更多」抽屉里打开，否则用户再也看不到画面/链路读数",
            SessionDock.rows().any { it.id == SessionDock.ROW_DETAIL },
        )
    }

    @Test
    fun `摄像头、声音、文件不再占底栏——它们在会话控制页上`() {
        val ids = slots().map { it.id }
        // 用户 2026-12-12：这三条通道已经有专门的落地页，画面层再放一遍就是两处入口、两套状态。
        for (id in listOf(SessionDock.CAMERA, SessionDock.AUDIO, SessionDock.FILE)) {
            assertFalse("$id 不该再出现在画面层底栏（控制页已有同一通道）", ids.contains(id))
        }
        // 剩下四枚一个都不许再被动。
        for (id in listOf(SessionDock.KEYBOARD, SessionDock.MOUSE, SessionDock.UNLOCK, SessionDock.MORE)) {
            assertTrue("$id 被挤掉了", ids.contains(id))
        }
    }

    @Test
    fun `键盘与文件是一级入口`() {
        val ids = slots().map { it.id }
        for (id in SessionDock.LEVEL_ONE) {
            assertTrue("$id 必须在一级（底栏槽位）里", ids.contains(id))
        }
        assertTrue(SessionDock.LEVEL_ONE.contains(SessionDock.KEYBOARD))
        // 一级入口不许同时出现在抽屉里（否则「一级」这个说法就没有意义了）。
        val rows = SessionDock.rows().map { it.id }
        for (id in SessionDock.LEVEL_ONE) {
            assertFalse("$id 是一级入口，不该再在抽屉里出现一份", rows.contains(id))
        }
    }

    @Test
    fun `解锁的状态小字要跟着状态走，并同时进读屏描述`() {
        val on = slots(unlock = "解锁·停")
        assertEquals("解锁·停", on.single { it.id == SessionDock.UNLOCK }.label)
        assertTrue(on.single { it.id == SessionDock.UNLOCK }.description.contains("解锁·停"))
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
    }

    @Test
    fun `既有功能一个都不许丢——抽屉里逐项都在，并多出「详情」`() {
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
            SessionDock.ROW_WHEEL_BAR,
            SessionDock.ROW_PRIVACY,
            SessionDock.ROW_PRIVACY_BLOCK_INPUT,
            SessionDock.ROW_PRIVACY_MUTE_LINK,
            SessionDock.ROW_UNLOCK_SERVICE,
            SessionDock.ROW_SENSITIVITY,
            SessionDock.ROW_DETAIL,
        )
        val actual = SessionDock.rows().map { it.id }.toSet()
        assertEquals("抽屉里的行必须与这张清单逐项相等", expected, actual)
        val rows = SessionDock.rows()
        for (id in listOf(SessionDock.ROW_PRIVACY_BLOCK_INPUT, SessionDock.ROW_PRIVACY_MUTE_LINK)) {
            assertEquals("$id 必须在远程分组里", SessionDock.GROUP_REMOTE, rows.first { it.id == id }.group)
        }
    }

    @Test
    fun `锁屏远端与远程解锁两行已从抽屉删除——底栏两枚槽位保持不动，解锁服务保留`() {
        // 2026-12-30（用户 08:13）：抽屉里的「锁屏远端」「远程解锁」与底栏「锁屏」「解锁」是同一个动作。
        val rowIds = SessionDock.rows().map { it.id }
        assertFalse(
            "锁屏远端与底栏「锁屏」槽重复，抽屉里不该再有一行",
            rowIds.contains(SessionDock.LOCK_SCREEN),
        )
        assertFalse(
            "远程解锁与底栏「解锁」槽重复，抽屉里不该再有一行",
            rowIds.contains(SessionDock.UNLOCK),
        )
        val slotIds = slots().map { it.id }
        assertTrue("底栏「锁屏」槽必须保持不动", slotIds.contains(SessionDock.LOCK_SCREEN))
        assertTrue("底栏「解锁」槽必须保持不动", slotIds.contains(SessionDock.UNLOCK))
        // 用户原话写「解锁服务」，但与底栏解锁按钮同动作的是「远程解锁」行；解锁服务行保留
        // （它是启停被控端解锁服务的唯一入口）。
        val service = SessionDock.rows().single { it.id == SessionDock.ROW_UNLOCK_SERVICE }
        assertEquals("解锁服务行仍在远端分组", SessionDock.GROUP_REMOTE, service.group)
        assertEquals(SessionDock.RowLayout.COMPACT, service.layout)
    }

    @Test
    fun `显示、输入、远端三组是紧凑按钮，断开、详情、灵敏度仍是整宽行`() {
        val rows = SessionDock.rows()
        val compactGroups = setOf(SessionDock.GROUP_VIEW, SessionDock.GROUP_INPUT, SessionDock.GROUP_REMOTE)
        for (row in rows) {
            val want = if (row.group in compactGroups) SessionDock.RowLayout.COMPACT else SessionDock.RowLayout.FULL
            assertEquals("${row.id}（${row.group}）的排布口径", want, row.layout)
        }
        // 逐组钉住成员与顺序：紧凑化只改排布，不改分组与顺序。
        assertEquals(
            listOf(
                SessionDock.ROW_FIT, SessionDock.ROW_ACTUAL, SessionDock.ROW_ZOOM_IN,
                SessionDock.ROW_ZOOM_OUT, SessionDock.ROW_DIAG,
            ),
            rows.filter { it.group == SessionDock.GROUP_VIEW }.map { it.id },
        )
        assertEquals(
            listOf(
                SessionDock.ROW_ROTATE, SessionDock.ROW_LOCK, SessionDock.ROW_LATCH_LEFT,
                SessionDock.ROW_LATCH_MIDDLE, SessionDock.ROW_MODE, SessionDock.ROW_WHEEL_BAR,
            ),
            rows.filter { it.group == SessionDock.GROUP_INPUT }.map { it.id },
        )
        assertEquals(
            listOf(
                SessionDock.ROW_PRIVACY, SessionDock.ROW_PRIVACY_BLOCK_INPUT,
                SessionDock.ROW_PRIVACY_MUTE_LINK, SessionDock.ROW_UNLOCK_SERVICE,
            ),
            rows.filter { it.group == SessionDock.GROUP_REMOTE }.map { it.id },
        )
        // 危险行、详情、灵敏度保持整宽。
        val full = rows.filter { it.layout == SessionDock.RowLayout.FULL }.map { it.id }
        assertEquals(
            listOf(SessionDock.ROW_DISCONNECT, SessionDock.ROW_DETAIL, SessionDock.ROW_SENSITIVITY),
            full,
        )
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
        assertEquals("断开连接要排在整张抽屉的最上面", SessionDock.ROW_DISCONNECT, rows[0].id)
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
        assertEquals(
            "两行的说明不许一模一样（不然读屏分不出点的是哪个）",
            rows.size,
            rows.map { it.description }.toSet().size,
        )
    }

    @Test
    fun `上限不是当前布局的快照`() {
        // 反向证据：上限必须比现在的布局**宽**，否则「放得下」这条判据以后再也不会红。
        // 360dp 竖屏 / 48dp 每枚 = 物理上限 7 枚；当前 7 槽布局恰好占满。上限是
        // 物理天花板而不是布局快照：想加第 8 枚，先证明 360dp 放得下，再改这里。
        assertEquals(
            "SLOT_MAX 是 360dp 竖屏的物理上限（48dp × 7）",
            7,
            SessionDock.SLOT_MAX,
        )
        assertTrue(slots().size <= SessionDock.SLOT_MAX)
        assertTrue(slots().size > SessionDock.LEVEL_ONE.size)
    }

    @Test
    fun `第二行 5 枚快捷动作顺序固定——与抽屉行同源，且不是槽位`() {
        val actions = SessionDock.quickActions()
        assertEquals("第二行固定 5 枚", 5, actions.size)
        assertEquals("QUICK_MAX 是第二行上限", 5, SessionDock.QUICK_MAX)
        assertEquals(
            "顺序固定：适应屏幕 / 旋转方向 / 隐私屏 / 按住左键 / 按住中键",
            listOf(
                SessionDock.ROW_FIT,
                SessionDock.ROW_ROTATE,
                SessionDock.ROW_PRIVACY,
                SessionDock.ROW_LATCH_LEFT,
                SessionDock.ROW_LATCH_MIDDLE,
            ),
            actions.map { it.id },
        )
        assertFalse(
            "指针模式不许再进第二行（NYCD-488：一点即静默改输入语义、易误触）",
            actions.any { it.id == SessionDock.ROW_MODE },
        )
        assertTrue(
            "指针模式仍留在抽屉行里（主动去切时才用）",
            SessionDock.rows().any { it.id == SessionDock.ROW_MODE },
        )
        assertEquals(SessionDock.QUICK_IDS, actions.map { it.id })
        val slotIds = slots().map { it.id }
        val rows = SessionDock.rows().associateBy { it.id }
        for (action in actions) {
            assertFalse("快捷动作 ${action.id} 不是第一行槽位", slotIds.contains(action.id))
            assertTrue("${action.id} 的短标签不能为空", action.label.isNotBlank())
            assertTrue("${action.id} 缺少读屏说明", action.description.length >= 8)
            assertEquals("文案必须与抽屉行同源", rows.getValue(action.id).label, action.label)
            assertEquals("说明必须与抽屉行同源", rows.getValue(action.id).description, action.description)
        }
        assertEquals("SLOT_MAX 仍是第一行的 7", 7, SessionDock.SLOT_MAX)
        assertEquals("第一行仍是 7 枚槽位", SessionDock.SLOT_MAX, slots().size)
    }

    @Test
    fun `第二行折叠默认展开，切换与坏值回落都有确定结果`() {
        assertTrue("默认展开", SessionDock.QuickFold.DEFAULT_EXPANDED)
        assertEquals("没存过就展开", SessionDock.QuickFold(expanded = true), SessionDock.QuickFold.decode(null))
        assertEquals(SessionDock.QuickFold(expanded = true), SessionDock.QuickFold.decode(true))
        assertEquals(SessionDock.QuickFold(expanded = false), SessionDock.QuickFold.decode(false))
        assertFalse("点一次收起", SessionDock.QuickFold().toggled().expanded)
        assertTrue("再点一次展开", SessionDock.QuickFold(expanded = false).toggled().expanded)
    }

    @Test
    fun `有状态快捷动作的高亮只由状态机推——隐私屏、按住左键、按住中键`() {
        assertFalse(
            "隐私屏关不高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_PRIVACY, privacyOn = false, leftLatched = false, middleLatched = false,
            ),
        )
        assertTrue(
            "隐私屏开高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_PRIVACY, privacyOn = true, leftLatched = false, middleLatched = false,
            ),
        )
        assertTrue(
            "左键锁存高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_LATCH_LEFT, privacyOn = false, leftLatched = true, middleLatched = false,
            ),
        )
        assertFalse(
            "左键松开不高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_LATCH_LEFT, privacyOn = false, leftLatched = false, middleLatched = true,
            ),
        )
        assertTrue(
            "中键锁存高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_LATCH_MIDDLE, privacyOn = false, leftLatched = false, middleLatched = true,
            ),
        )
        assertFalse(
            "中键松开不高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_LATCH_MIDDLE, privacyOn = true, leftLatched = true, middleLatched = false,
            ),
        )
        assertFalse(
            "指针模式不再是快捷动作，不参与高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_MODE, privacyOn = true, leftLatched = true, middleLatched = true,
            ),
        )
        assertFalse(
            "适应屏幕不靠高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_FIT, privacyOn = true, leftLatched = true, middleLatched = true,
            ),
        )
        assertFalse(
            "旋转方向不靠高亮",
            SessionDock.quickActionActive(
                SessionDock.ROW_ROTATE, privacyOn = true, leftLatched = true, middleLatched = true,
            ),
        )
    }

    @Test
    fun `录像槽投影随录制状态切换——录制中红色停止方块，空闲恢复原图标`() {
        val idle = SessionDock.recordUi(recording = false)
        val recording = SessionDock.recordUi(recording = true)
        assertFalse("空闲不是录制态", idle.recording)
        assertEquals("空闲恢复原图标", SessionDock.Icon.POWER, idle.icon)
        assertEquals("空闲用主前景色", UiPalette.INK_ARGB, idle.colorArgb)
        assertTrue("空闲读屏说明是开始录像", idle.description.contains("开始录制"))
        assertTrue("录制中必须是录制态", recording.recording)
        assertEquals("录制中必须是停止方块图标", SessionDock.Icon.STOP, recording.icon)
        assertEquals("录制中图标/文字必须是红色（危险文字色）", UiPalette.DANGER_INK_ARGB, recording.colorArgb)
        val red = recording.colorArgb shr 16 and 0xFF
        val green = recording.colorArgb shr 8 and 0xFF
        val blue = recording.colorArgb and 0xFF
        assertTrue("录制态颜色必须是红色：r=$red g=$green b=$blue", red > green && red > blue)
        assertTrue("录制中读屏说明切到停止录像", recording.description.contains("停止录像"))
        assertNotEquals("两态读屏说明必须不同", idle.description, recording.description)
        val slot = slots().single { it.id == SessionDock.RECORD }
        assertEquals("底栏初建与投影同源（图标）", idle.icon, slot.icon)
        assertEquals("底栏初建与投影同源（说明）", idle.description, slot.description)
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
