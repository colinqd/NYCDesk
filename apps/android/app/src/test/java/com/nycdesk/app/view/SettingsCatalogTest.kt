package com.nycdesk.app.view

import com.nycdesk.app.view.SettingsCatalog.Group
import org.junit.Assert.*
import org.junit.Test
import java.io.File

/**
 * 设置的分类与去重（`nycd-settings-ia-spec.md` §2/§5）：每项唯一、重复入口不再存在。
 *
 * 2026-12-08（NYCD-186）用户把设置页再收一轮：**信令服务器 / 被控端 / 主控端三张卡整张删掉**，
 * 只留「通用」。管理入口与连接历史现在在主控页/被控端页就地，所以这里除了「旧 id 不在清单里」，
 * 还钉住三张卡本身不存在 —— 将来谁想把角色卡加回来，会先撞上这条断言。
 */
class SettingsCatalogTest {

    @Test
    fun onlyTheGeneralGroupSurvives() {
        assertEquals(listOf("通用"), SettingsCatalog.GROUPS.map { it.title })
        assertEquals(
            listOf("安全与身份", "远程解锁服务", "外观与操作", "诊断", "关于"),
            SettingsCatalog.GENERAL_SECTIONS,
        )
    }

    @Test
    fun mediaAuthorizationHasNoSwitchLeft() {
        // 用户 2026-12-10：「摄像头、麦克风和输入三项全部默认开启。不设置关闭选项，
        // 如果我需要的话会要求你重新设置。」所以「媒体支持」小节、两个开关、
        // 被控端页那张只读的「媒体授权」卡全部删除 —— 不是灰掉、不是折叠。
        assertFalse("「媒体支持」不该再是通用组的一节", SettingsCatalog.GENERAL_SECTIONS.contains("媒体支持"))
        for (id in listOf(
            "general_media_camera",
            "general_media_microphone",
            "settings_allow_input",
            "settings_allow_camera",
            "settings_allow_audio",
        )) {
            assertNull("「$id」不该再是设置项", SettingsCatalog.item(id))
        }
        assertTrue(
            "清单里不许再有任何媒体授权行",
            SettingsCatalog.ITEMS.none { it.section == "媒体支持" },
        )
    }

    @Test
    fun generalSectionsKeepTheListedOrder() {
        assertEquals(SettingsCatalog.GENERAL_SECTIONS, SettingsCatalog.sections(Group.GENERAL))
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
    fun everyEditableSettingHasExactlyOneRow() {
        val editable = SettingsCatalog.ITEMS.filter { it.editable }
        assertEquals(2, editable.size)
        assertEquals(
            listOf(SettingsCatalog.GENERAL_SESSION_PIN, SettingsCatalog.GENERAL_WHEEL),
            editable.map { it.id },
        )
    }

    @Test
    fun roleCardsAreGoneNotFoldedNotGreyedOut() {
        // 「清除卡片和内容」是整张消失：折叠/灰掉都还占着位置，用户看到的仍是两张没用的卡。
        for (id in listOf("settings_controlled_card", "settings_controller_card", "settings_signaling_card")) {
            assertNull("「$id」不该再是设置项", SettingsCatalog.item(id))
        }
        assertEquals(false, SettingsCatalog.ITEMS.any { it.group != Group.GENERAL })
        assertFalse(
            "角色卡里的那把旧 id 也不许留着",
            SettingsCatalog.ITEMS.any {
                it.id == "controlled_pair_code" ||
                    it.id == "controller_signaling_server" ||
                    it.id == "controller_direct_default_port"
            },
        )
    }

    @Test
    fun startupSectionIsGoneBecauseAndroidHasNoAutostart() {
        // 「启动」段在 Android 上只是自述：没有开机自启、没有托盘、没有开关可点（NYCD-186 简化）。
        assertNull("「启动」不该再是设置项", SettingsCatalog.item("general_startup"))
        assertFalse("「启动」不该再是通用组的一节", SettingsCatalog.GENERAL_SECTIONS.contains("启动"))
        assertFalse(
            "整份清单里也不许留着它",
            SettingsCatalog.ITEMS.any { it.id == "general_startup" || it.section == "启动" },
        )
    }

    @Test
    fun deletedDuplicatesStayDeletedAndHaveANewHome() {
        for ((removed, home) in SettingsCatalog.REMOVED_DUPLICATES) {
            assertNull("「$removed」不该再出现在设置清单里", SettingsCatalog.item(removed))
            val owner = SettingsCatalog.item(home)
            assertTrue(
                "「$removed」的现位置「$home」必须在清单里或是一个说得出的界面位置",
                owner != null || home.startsWith("主控页") || home.startsWith("被控端页"),
            )
        }
    }

    @Test
    fun pairingCodeIsEditedOnTheControllerPageOnly() {
        // 配对码在连接页输入；设置里不再有任何一行提到它。
        assertEquals(false, SettingsCatalog.ITEMS.any { it.id.contains("pairing") || it.id == "controlled_pair_code" })
    }

    @Test
    fun deviceInfoLivesOnlyInSettings() {
        val item = SettingsCatalog.item(SettingsCatalog.GENERAL_DEVICE_INFO)
        assertNotNull("设置页要有设备信息卡", item)
        assertEquals("settings_device_info_card", SettingsCatalog.GENERAL_DEVICE_INFO)
        assertEquals("设备信息", item!!.title)
        assertEquals(Group.GENERAL, item.group)

        val source = File("src/main/java/com/nycdesk/app/MainActivity.kt").readText()
        assertEquals("主控页不许再有「本机设备 ID」卡", 0, source.split("\"本机设备 ID\"").size - 1)
        assertEquals("被控页那份同一个设备 ID 也不许留着", 0, source.split("controlledIdentityRow").size - 1)
        assertEquals("主控页的 deviceIdRow 不许留着", 0, source.split("deviceIdRow").size - 1)
        assertTrue("设置页那张卡必须在代码里", source.contains("settingsDeviceIdRow"))
        assertTrue("设备 ID 与指纹两行都要可复制", source.contains("settingsFingerprintRow"))
    }

    @Test
    fun everyRowExplainsItself() {
        assertTrue(SettingsCatalog.ITEMS.all { it.title.isNotBlank() })
        // 一行可以不写说明，但**只能**是登记过的那些（用户 2026-12-18 裁决删掉「清除直连身份」的
        // 「只清直连被控端的记录…」）。这样「顺手把 note 清空」仍会红，断言没有退化成摆设。
        val silentRows = setOf(SettingsCatalog.GENERAL_CLEAR_DIRECT)
        assertTrue(
            SettingsCatalog.ITEMS.all { it.note.isNotBlank() || it.id in silentRows },
        )
        val version = SettingsCatalog.item(SettingsCatalog.GENERAL_VERSION)
        assertTrue(version != null && version.group == Group.GENERAL)
    }
}
