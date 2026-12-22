package com.nycdesk.app.view

import com.nycdesk.app.view.ConnectScreen.Alt
import com.nycdesk.app.view.ConnectScreen.Capability
import com.nycdesk.app.view.ConnectScreen.Field
import com.nycdesk.app.view.ConnectScreen.Mode
import com.nycdesk.app.view.ConnectScreen.Phase
import com.nycdesk.app.view.ConnectScreen.Role
import org.junit.Assert.*
import org.junit.Test

/**
 * 连接页「角色 × 连接方式」的表驱动断言（`docs/ui-ia.md` §3）。
 *
 * 两个能力表不是随手编的，是三端今天的**事实**（同文档 §4，证据在报告里）：
 *   - Android 可作为主控端：直连（NYCD-163）或经信令服务器；被控端**直连**（NYCD-191）
 *     与**信令注册**（NYCD-193）；
 *   - 桌面端（Windows/Linux）只能直连，且能当被控端。
 * 表驱动就是为这件事服务的：同一份 `plan()` 换一张能力表，界面结构不变、只是入口的
 * 可用性和文案变 —— 这正是三端共用一套信息架构的意思。
 */
class ConnectScreenTest {

    private val android = Capability(
        name = "Android 端",
        controllerDirect = true,
        controllerSignaling = true,
        controlledDirect = true,
        controlledSignaling = true,
        summary = "Android 端可作主控端直连或经信令连接；被控端支持直连（监听端口 + 配对码）与信令注册。",
    )

    /** NYCD-191 之前的事实：被控端整端未实现。用来钉「角色级缺口」那条文案。 */
    private val androidWithoutControlled = android.copy(
        controlledDirect = false,
        controlledSignaling = false,
        summary = "Android 端作为主控端可以直连被控端、或经信令服务器连接；被控端（允许别人控制我）还未实现。",
    )

    private val desktop = Capability(
        name = "桌面端",
        controllerDirect = true,
        controllerSignaling = false,
        controlledDirect = true,
        controlledSignaling = true,
        summary = "桌面端主控目前只能直连；经信令服务器查找还未实现。",
    )

    /** 一组期望值。字段用 list 比较而不是 containsAll：多显示的字段同样是错。 */
    private data class Row(
        val role: Role,
        val mode: Mode,
        val supported: Boolean,
        val fields: List<Field>,
        val primaryLabel: String,
        val altMode: Mode?,
    )

    private fun assertRow(cap: Capability, row: Row) {
        val plan = ConnectScreen.plan(row.role, row.mode, cap)
        val where = "${cap.name}/${row.role}/${row.mode}"
        assertEquals("$where 字段", row.fields, plan.fields)
        assertEquals("$where 支持与否", row.supported, plan.primaryEnabled)
        assertEquals("$where 主操作文案", row.primaryLabel, plan.primaryLabel)
        assertEquals("$where 出路", row.altMode, plan.alt?.mode)
        if (row.supported) {
            assertNull("$where 可用时不该有说明", plan.notice)
            assertTrue("$where 可用时给详情", plan.details)
        } else {
            assertNotNull("$where 不可用时必须解释", plan.notice)
            assertTrue("$where 必须写明本端暂不支持", plan.notice!!.contains("本端暂不支持"))
            assertTrue("$where 必须给出原因", plan.notice!!.contains(cap.summary))
            assertFalse("$where 不可用时不给详情", plan.details)
        }
    }

    @Test
    fun androidCapability_controllerBothModesAndControlledDirect() {
        val rows = listOf(
            Row(Role.CONTROLLER, Mode.DIRECT, true,
                listOf(Field.PEER_ADDRESS, Field.PEER_PORT, Field.PAIRING_CODE),
                "连接", null),
            Row(Role.CONTROLLER, Mode.SIGNALING, true,
                listOf(Field.SERVER, Field.PAIRING_CODE),
                "连接", null),
            Row(Role.CONTROLLED, Mode.DIRECT, true,
                listOf(Field.LOCAL_PORT, Field.PAIRING_CODE),
                "开始允许被控", null),
            Row(Role.CONTROLLED, Mode.SIGNALING, true,
                listOf(Field.SERVER, Field.PAIRING_CODE),
                "开始允许被控", null),
        )
        rows.forEach { assertRow(android, it) }
    }

    /**
     * 界面用的能力表必须真的把直连打开（NYCD-163）。
     *
     * 上面那张本地表只是「这张表应该长这样」；这一条钉的是**出货的那个常量**——
     * 两者不一致时，单测全绿而用户在界面上仍然看到禁用的直连按钮。
     */
    @Test
    fun shippedAndroidCapability_supportsControllerDirect() {
        assertEquals(android, Capability.ANDROID)
        val plan = ConnectScreen.plan(Role.CONTROLLER, Mode.DIRECT, Capability.ANDROID)
        assertTrue("直连的主操作必须能按", plan.primaryEnabled)
        assertNull("支持了就不许再挂「改用信令服务器」", plan.alt)
        assertEquals("连接", plan.primaryLabel)
        assertEquals(
            "直连的字段就是地址/端口/配对码",
            listOf(Field.PEER_ADDRESS, Field.PEER_PORT, Field.PAIRING_CODE),
            plan.fields,
        )
    }

    @Test
    fun shippedAndroidCapability_supportsControlledDirect() {
        val plan = ConnectScreen.plan(Role.CONTROLLED, Mode.DIRECT, Capability.ANDROID)
        assertTrue("被控端直连的主操作必须能按（NYCD-191）", plan.primaryEnabled)
        assertEquals("开始允许被控", plan.primaryLabel)
        assertEquals(
            "被控端直连的字段就是本机端口/配对码",
            listOf(Field.LOCAL_PORT, Field.PAIRING_CODE),
            plan.fields,
        )
        val signaling = ConnectScreen.plan(Role.CONTROLLED, Mode.SIGNALING, Capability.ANDROID)
        assertTrue("信令被控已由 NYCD-193 交付，主操作必须能按", signaling.primaryEnabled)
    }

    @Test
    fun desktopCapability_controllerDirectAndControlledBothModes() {
        val rows = listOf(
            Row(Role.CONTROLLER, Mode.DIRECT, true,
                listOf(Field.PEER_ADDRESS, Field.PEER_PORT, Field.PAIRING_CODE),
                "连接", null),
            Row(Role.CONTROLLER, Mode.SIGNALING, false,
                listOf(Field.SERVER, Field.PAIRING_CODE),
                "本端暂不支持", Mode.DIRECT),
            Row(Role.CONTROLLED, Mode.DIRECT, true,
                listOf(Field.LOCAL_PORT, Field.PAIRING_CODE),
                "开始允许被控", null),
            Row(Role.CONTROLLED, Mode.SIGNALING, true,
                listOf(Field.SERVER, Field.PAIRING_CODE),
                "开始允许被控", null),
        )
        rows.forEach { assertRow(desktop, it) }
    }

    /** 「改用另一个方式」这条出路必须真的能走：目标模式在同一能力表下可用。 */
    @Test
    fun altAction_alwaysLeadsToSupportedMode() {
        for (cap in listOf(android, desktop, androidWithoutControlled)) {
            for (role in Role.entries) {
                for (mode in Mode.entries) {
                    val plan = ConnectScreen.plan(role, mode, cap)
                    val alt: Alt = plan.alt ?: continue
                    assertTrue(
                        "${cap.name}/$role/$mode 的出路指向了不可用模式",
                        cap.supports(role, alt.mode),
                    )
                    assertEquals(
                        "出路文案与目标模式不一致",
                        "改用" + alt.mode.label,
                        alt.label,
                    )
                }
            }
        }
    }

    /** 角色级的能力缺口不能被说成「这个方式不支持」：整端没做就是整端没做。 */
    @Test
    fun unsupportedRole_blamesTheRoleNotTheMode() {
        val plan = ConnectScreen.plan(Role.CONTROLLED, Mode.DIRECT, androidWithoutControlled)
        assertTrue(plan.notice!!.contains("本端暂不支持被控端"))
    }

    /** 两个方式看到的字段集合必须不相交（直连不出现「服务器」，信令不出现「被控端地址/端口」）。 */
    @Test
    fun fieldsNeverMixTheTwoModes() {
        for (role in Role.entries) {
            val direct = ConnectScreen.plan(role, Mode.DIRECT, desktop).fields
            val signaling = ConnectScreen.plan(role, Mode.SIGNALING, desktop).fields
            assertFalse("直连不该出现服务器字段", direct.contains(Field.SERVER))
            assertFalse(
                "信令不该出现直连的对端/本机地址字段",
                signaling.contains(Field.PEER_ADDRESS) ||
                    signaling.contains(Field.PEER_PORT) ||
                    signaling.contains(Field.LOCAL_PORT),
            )
        }
    }

    /**
     * 状态词是三端共用的一套：不许各端自己换说法。
     *
     * 词表现在只有两处：这个 [Phase]（状态机）与状态条那一段的拼法（[AppShell.connectLabel]）。
     * 页面自己再印一遍的那行已删（2026-12-13）——同一屏顶部徽标、页内状态行、底部状态条
     * 各写一次「已连接」，用户没法判断哪个是准的。
     */
    @Test
    fun statusWords_areTheSharedSet() {
        assertEquals(
            listOf("未连接", "连接中", "已连接", "失败"),
            Phase.entries.map { it.label },
        )
        assertEquals("连接 已连接", AppShell.connectLabel(Phase.CONNECTED))
        assertEquals("连接 失败", AppShell.connectLabel(Phase.FAILED))
    }

    /**
     * 重建时从实例状态取回连接方式：名字对得上就用它，对不上/没有就用默认值。
     *
     * 这条守的是「重建不该改变用户的选择」：`selectedMode` 是普通字段，Activity 一重建就退回
     * 声明时的默认值（信令），于是「直连模式下旋转一下」会变成信令。
     */
    @Test
    fun modeFrom_restoresSavedModeAndFallsBack() {
        assertEquals(Mode.DIRECT, ConnectScreen.modeFrom("DIRECT", Mode.SIGNALING))
        assertEquals(Mode.SIGNALING, ConnectScreen.modeFrom("SIGNALING", Mode.DIRECT))
        assertEquals("没有存过就用默认值", Mode.SIGNALING, ConnectScreen.modeFrom(null, Mode.SIGNALING))
        assertEquals("名字对不上（旧版本/脏数据）也用默认值", Mode.DIRECT, ConnectScreen.modeFrom("TUNNEL", Mode.DIRECT))
    }
}
