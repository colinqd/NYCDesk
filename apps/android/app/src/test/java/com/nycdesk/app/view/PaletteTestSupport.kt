package com.nycdesk.app.view

/**
 * 配色对比度单测的公共常量与格式化夹具。
 *
 * 为什么抽出来：`MousePanelPaletteTest` 与 `UiPaletteTest` 各抄了一份 `white`/`black`/`pct`。
 * 两种极端背景（白色远端与纯黑区域）是半透明面板对比度判据的共同前提，
 * 抄两份时一边改了背景值另一边不会跟着变。
 */
internal val white = 0xFFFFFFFF.toInt()
internal val black = 0xFF000000.toInt()

internal fun pct(value: Double): String = String.format(java.util.Locale.US, "%.2f:1", value)
