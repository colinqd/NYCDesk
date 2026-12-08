package com.nycdesk.app.view

/**
 * 设置页「设备信息」卡的结论（NYCD-186）：设备 ID、指纹、身份状态三行，前两行可复制。
 *
 * 为什么挪到设置页再由一份模型给结论：主控页与被控页原本各有一张一模一样的卡（用户原话
 * 「设备信息卡片和内容都相同」），两处的更新时机还各写了一遍。现在只有一处，判据也只在
 * 这里：哪一行有值、哪一行能复制、身份不可用时那句话写什么。
 *
 * 零 `android.*`，JVM 单测直接跑（假数据源断言文本与复制回调，见 [DeviceInfoModelTest]）。
 */
object DeviceInfoModel {

    /** 设置清单里这张卡的 id（断言钉住：主控页/被控页不许再有同名区块）。 */
    const val CARD_ID = "settings_device_info_card"

    /** 一行。 [copyable] 为真时界面才挂「点击复制」，否则它只是一句状态。 */
    data class Field(
        val id: String,
        val label: String,
        val value: String,
        val copyable: Boolean,
        val note: String,
    )

    data class Model(
        val cardId: String,
        val fields: List<Field>,
    )

    /**
     * 点击一行的复制动作：能复制的才把 (标签, 值) 交给 [sink]（界面那边就是剪贴板）。
     *
     * 判据留在这里而不是界面上，是为了让「哪一行点得动」能被单测钉住 —— 身份不可用时
     * 复制一个「不可用：…」进剪贴板是纯粹的噪声。
     */
    fun copy(field: Field, sink: (String, String) -> Unit): Boolean {
        if (!field.copyable) return false
        sink(field.label, field.value)
        return true
    }

    /**
     * @param deviceId 设备 ID；不可用时为 null
     * @param fingerprint 指纹（hex）；不可用时为 null
     * @param reason 不可用的原因（「读取中…」「不可用：…」）；可用时传 null
     * @param hardwareBacked 私钥是否在 TEE/StrongBox 里；null = 不知道
     */
    fun build(
        deviceId: String?,
        fingerprint: String?,
        reason: String?,
        hardwareBacked: Boolean? = null,
    ): Model {
        val available = deviceId != null && fingerprint != null
        val placeholder = reason ?: "不可用"
        return Model(
            cardId = CARD_ID,
            fields = listOf(
                Field(
                    id = "device_info_id",
                    label = "设备 ID",
                    value = deviceId ?: placeholder,
                    copyable = deviceId != null,
                    note = "被控端在会话里用它认出这台手机",
                ),
                Field(
                    id = "device_info_fingerprint",
                    label = "指纹",
                    value = fingerprint ?: placeholder,
                    copyable = fingerprint != null,
                    note = "设备公钥的缩写；身份变了会被对端拒绝",
                ),
                Field(
                    id = "device_info_identity",
                    label = "身份状态",
                    value = when {
                        !available -> placeholder
                        hardwareBacked == true -> "可用 · 硬件密钥"
                        hardwareBacked == false -> "可用 · 软件密钥"
                        else -> "可用"
                    },
                    copyable = false,
                    note = "私钥在 AndroidKeyStore 里，永不导出；这里只读，不提供修改",
                ),
            ),
        )
    }
}
