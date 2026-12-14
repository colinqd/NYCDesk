package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.widget.TextView
import com.nycdesk.app.R

/**
 * 文件管理页的两枚小控件（动作按钮与灰色说明）。
 *
 * 顶层函数而不是某个类的方法：这张页面的三块（外壳、列表、动作条）都要用它们，
 * 挂到任何一块上都会让那一块的函数数顶到 detekt 的上限。
 */

fun fmActionButton(
    context: Context,
    ui: Ui,
    label: String,
    enabled: Boolean,
    onClick: () -> Unit,
): TextView = TextView(context).apply {
    text = label
    gravity = Gravity.CENTER
    textSize = 12f
    setTextColor(ui.color(R.color.nyc_primary))
    setPadding(ui.dp(8), ui.dp(10), ui.dp(8), ui.dp(10))
    isEnabled = enabled
    alpha = if (enabled) 1f else 0.45f
    setOnClickListener { if (enabled) onClick() }
}

fun fmHint(context: Context, ui: Ui, text: String): TextView = TextView(context).apply {
    this.text = text
    textSize = 11f
    setTextColor(ui.color(R.color.nyc_text_weak))
    setPadding(ui.dp(16), ui.dp(8), ui.dp(16), ui.dp(8))
    gravity = Gravity.START
}
