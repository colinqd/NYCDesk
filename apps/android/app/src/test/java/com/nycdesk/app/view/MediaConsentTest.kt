package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 媒体支持的两个开关（NYCD-186）：设置 → 通用里可切换并持久化，被控端页只读、没有第二个开关。
 *
 * 安全口径要逐字钉住：关闭时对方的请求**被明确拒绝**（不是一直转圈），改完要重启被控才生效。
 */
class MediaConsentTest {

    private val activitySource: String by lazy {
        val file = File("src/main/java/com/nycdesk/app/MainActivity.kt")
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        file.readText()
    }

    private fun occurrences(text: String, needle: String): Int = text.split(needle).size - 1

    @Test
    fun defaultsAreDenied() {
        assertFalse(MediaConsent.default())
        assertEquals("未允许", MediaConsent.stateText(allowed = false))
        assertEquals("已允许", MediaConsent.stateText(allowed = true))
        assertEquals(
            listOf(MediaConsent.CAMERA_TITLE, MediaConsent.MICROPHONE_TITLE),
            MediaConsent.readonlyRows(false, false).map { it.first },
        )
    }

    @Test
    fun deniedNoteSaysThePeerGetsAnExplicitRefusal() {
        val denied = MediaConsent.note(allowed = false)
        assertTrue("关闭时要说清对方看到的是明确拒绝：$denied", denied.contains("明确拒绝"))
        assertTrue(denied.contains("被控端尚未允许"))
        assertTrue("生效时机也要写：$denied", denied.contains(MediaConsent.RESTART_NOTE))
        assertEquals(
            "允许时只剩生效时机",
            MediaConsent.RESTART_NOTE,
            MediaConsent.note(allowed = true),
        )
    }

    @Test
    fun readonlyRowsCarryStateAndNote() {
        val rows = MediaConsent.readonlyRows(cameraAllowed = true, microphoneAllowed = false)
        assertTrue(rows[0].second.startsWith("已允许"))
        assertTrue(rows[1].second.startsWith("未允许"))
        assertTrue(rows[1].second.contains("明确拒绝"))
    }

    @Test
    fun switchesAreOnlyInSettingsAndTheControlledPageIsReadOnly() {
        // 开关只有一处：设置 → 通用 → 媒体支持（定义一次 + 两个开关各用一次）。
        assertEquals(3, occurrences(activitySource, "mediaSwitchRow("))
        assertTrue("两处读都必须走同一份模型", activitySource.contains("MediaConsent.readonlyRows"))

        val controlledPage = activitySource.substring(
            activitySource.indexOf("private fun buildControlledPage"),
            activitySource.indexOf("private fun buildSettingsPage"),
        )
        assertEquals("被控端页不许再有可编辑开关", 0, occurrences(controlledPage, "Switch("))
        assertTrue("被控端页要给出「在设置里改」的出路", controlledPage.contains("MediaConsent.CHANGE_IN_SETTINGS"))
    }

    @Test
    fun settingsCatalogListsBothSwitchesUnderMedia() {
        for (id in listOf(SettingsCatalog.GENERAL_MEDIA_CAMERA, SettingsCatalog.GENERAL_MEDIA_MICROPHONE)) {
            val item = SettingsCatalog.item(id)
            assertTrue("「$id」要在设置清单里", item != null)
            assertEquals(MediaConsent.SECTION, item!!.section)
            assertTrue("默认关闭 + 生效时机要写进说明：${item.note}", item.note.contains("默认关闭"))
            assertTrue(item.note.contains("重启"))
        }
    }
}
