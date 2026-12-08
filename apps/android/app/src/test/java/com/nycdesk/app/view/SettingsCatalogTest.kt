package com.nycdesk.app.view

import com.nycdesk.app.view.SettingsCatalog.Group
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 设置的分类与去重（`nycd-settings-ia-spec.md` §2/§5）：分组顺序、每项唯一、重复入口不再存在。
 *
 * 这批断言的靶子是**重复**：改前同一个值能在两处改（连接页详情 / 服务器表单 / 会话抽屉），
 * 两处都对、也都能连，只是改了其中一处之后另一处还是旧值。删掉重复之后，这里断言
 * 「旧 id 不在清单里」且「新位置在清单里」—— 将来谁想把它加回去，会先撞上这条断言。
 */
class SettingsCatalogTest {

    @Test
    fun groupsFollowTheSpecOrder() {
        assertEquals(
            listOf("被控端", "主控端", "信令服务器", "通用"),
            SettingsCatalog.GROUPS.map { it.title },
        )
        assertEquals(
            listOf("启动", "安全与身份", "远程解锁服务", "外观与操作", "诊断", "关于"),
            SettingsCatalog.GENERAL_SECTIONS,
        )
    }

    @Test
    fun generalSectionsKeepTheListedOrder() {
        assertEquals(
            listOf("启动", "安全与身份", "远程解锁服务", "外观与操作", "诊断", "关于"),
            SettingsCatalog.sections(Group.GENERAL),
        )
    }

    @Test
    fun everyGroupAndItemHasOneOwner() {
        val ids = SettingsCatalog.ITEMS.map { it.id }
        assertEquals(ids.size, ids.toSet().size)
        assertNull(SettingsCatalog.item("no_such_row"))
        for (group in SettingsCatalog.GROUPS) {
            assertTrue("「${group.title}」不能是空卡", SettingsCatalog.items(group).isNotEmpty())
        }
        assertEquals(
            SettingsCatalog.ITEMS.size,
            SettingsCatalog.GROUPS.sumOf { SettingsCatalog.items(it).size },
        )
    }

    @Test
    fun controlledGroupIsReadOnlyBecauseAndroidCannotBeControlled() {
        // 本端暂不支持被控端：这一组只放配对码与只读说明，不许出现可编辑项或假入口。
        assertTrue(SettingsCatalog.items(Group.CONTROLLED).none { it.editable })
        assertTrue(SettingsCatalog.items(Group.CONTROLLED).any { it.id == SettingsCatalog.CONTROLLED_CODE })
    }

    @Test
    fun everyEditableSettingHasExactlyOneRow() {
        val editable = SettingsCatalog.ITEMS.filter { it.editable }
        assertEquals(4, editable.size)
        assertEquals(
            listOf(
                SettingsCatalog.CONTROLLER_DEFAULT_PORT,
                SettingsCatalog.SERVERS_MANAGE,
                SettingsCatalog.GENERAL_SESSION_PIN,
                SettingsCatalog.GENERAL_WHEEL,
            ),
            editable.map { it.id },
        )
    }

    @Test
    fun deletedDuplicatesStayDeletedAndHaveANewHome() {
        for ((removed, home) in SettingsCatalog.REMOVED_DUPLICATES) {
            assertNull("「$removed」不该再出现在设置清单里", SettingsCatalog.item(removed))
            val owner = SettingsCatalog.item(home)
            assertTrue(
                "「$removed」的现位置「$home」必须在清单里或是一句界面位置说明",
                owner != null || home.startsWith("被控端页"),
            )
        }
    }

    @Test
    fun pairingCodeIsEditableOnTheControllerPageOnly() {
        // 配对码在连接页输入；设置里那一行是被控端的只读说明，不是第二个输入框。
        val code = SettingsCatalog.item(SettingsCatalog.CONTROLLED_CODE)
        assertTrue(code != null && !code.editable && code.group == Group.CONTROLLED)
        assertFalse(
            SettingsCatalog.ITEMS.any {
                it.id == "settings_pairing_code_field" || it.id == "controller_pairing_code_field"
            },
        )
    }

    @Test
    fun everyRowExplainsItself() {
        assertTrue(SettingsCatalog.ITEMS.all { it.title.isNotBlank() && it.note.isNotBlank() })
        val version = SettingsCatalog.item(SettingsCatalog.GENERAL_VERSION)
        assertTrue(version != null && version.group == Group.GENERAL)
    }
}
