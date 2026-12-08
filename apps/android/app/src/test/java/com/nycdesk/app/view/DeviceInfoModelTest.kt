package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 设置页「设备信息」卡（NYCD-186）：设备 ID 与指纹可复制、身份状态只读、不可用时不给假复制。
 *
 * 用假数据源断言两件事：**文本**（值/原因有没有写对）与**复制回调**（点击真的把哪一段交给了剪贴板）。
 */
class DeviceInfoModelTest {

    private val id = "nycd-9f2c1a7b3d4e"
    private val fingerprintHex = "A1B2.C3D4.E5F6.07A8"

    private fun model(
        deviceId: String? = id,
        fingerprint: String? = fingerprintHex,
        reason: String? = null,
        hardwareBacked: Boolean? = true,
    ) = DeviceInfoModel.build(deviceId, fingerprint, reason, hardwareBacked)

    @Test
    fun cardIsTheSettingsOne() {
        assertEquals("settings_device_info_card", DeviceInfoModel.CARD_ID)
        assertEquals(DeviceInfoModel.CARD_ID, model().cardId)
        assertEquals(
            listOf("device_info_id", "device_info_fingerprint", "device_info_identity"),
            model().fields.map { it.id },
        )
    }

    @Test
    fun deviceIdAndFingerprintShowTheirValuesAndCanBeCopied() {
        val fields = model().fields
        val deviceId = fields.single { it.id == "device_info_id" }
        val print = fields.single { it.id == "device_info_fingerprint" }
        assertEquals(id, deviceId.value)
        assertEquals(fingerprintHex, print.value)
        assertTrue(deviceId.copyable && print.copyable)

        // 复制回调：这才是界面点下去时真正发生的事（假数据源 = 记录被复制的内容）。
        val copied = mutableListOf<Pair<String, String>>()
        assertTrue(DeviceInfoModel.copy(deviceId) { label, value -> copied.add(label to value) })
        assertTrue(DeviceInfoModel.copy(print) { label, value -> copied.add(label to value) })
        assertEquals(listOf("设备 ID" to id, "指纹" to fingerprintHex), copied)
    }

    @Test
    fun identityStatusIsReadOnlyAndSaysWhereTheKeyLives() {
        val status = model().fields.single { it.id == "device_info_identity" }
        assertEquals("可用 · 硬件密钥", status.value)
        assertFalse("身份状态不是可以复制走的材料", status.copyable)
        assertFalse(DeviceInfoModel.copy(status) { _, _ -> throw AssertionError("不该复制") })
        assertTrue("说明要写清私钥在哪：${status.note}", status.note.contains("AndroidKeyStore"))
    }

    @Test
    fun unavailableIdentityIsNotCopied() {
        val fields = model(deviceId = null, fingerprint = null, reason = "不可用：KeystoreException").fields
        assertEquals("不可用：KeystoreException", fields[0].value)
        assertEquals("不可用：KeystoreException", fields[1].value)
        assertTrue(fields.none { it.copyable })
        assertTrue(
            "不可用时把同一句话念出来，而不是一块空白",
            fields.all { it.value.isNotBlank() },
        )
    }

    @Test
    fun softwareKeyIsStatedSoTheUserCanTellTheDifference() {
        assertEquals("可用 · 软件密钥", model(hardwareBacked = false).fields[2].value)
        assertEquals("可用", model(hardwareBacked = null).fields[2].value)
    }
}
