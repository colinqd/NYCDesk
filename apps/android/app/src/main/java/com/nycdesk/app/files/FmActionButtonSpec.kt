package com.nycdesk.app.files

/** 文件管理器动作的无平台视觉语义；Android View 只负责将其映射为具体样式。 */
enum class FmButtonTone { PRIMARY, SECONDARY, DANGER }

data class FmActionButtonSpec(
    val label: String,
    val enabled: Boolean,
    val tone: FmButtonTone = FmButtonTone.SECONDARY,
)
