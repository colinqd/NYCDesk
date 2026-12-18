package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.R

/**
 * 文件管理页的两枚小控件（动作按钮与灰色说明）。
 *
 * 顶层函数而不是某个类的方法：这张页面的三块（外壳、列表、动作条）都要用它们，
 * 挂到任何一块上都会让那一块的函数数顶到 detekt 的上限。
 */

/** 文件管理页里所有小字都是这一个形状：字号 + 调色板颜色；padding/gravity 由调用处补。 */
fun fmText(context: Context, ui: Ui, text: String, sizeSp: Float, colorRes: Int): TextView =
    TextView(context).apply {
        this.text = text
        textSize = sizeSp
        setTextColor(ui.color(colorRes))
    }

fun fmActionButton(
    context: Context,
    ui: Ui,
    label: String,
    enabled: Boolean,
    onClick: () -> Unit,
): TextView = fmText(context, ui, label, 12f, R.color.nyc_primary).apply {
    gravity = Gravity.CENTER
    setPadding(ui.dp(8), ui.dp(10), ui.dp(8), ui.dp(10))
    isEnabled = enabled
    alpha = if (enabled) 1f else 0.45f
    setOnClickListener { if (enabled) onClick() }
}

fun fmHint(context: Context, ui: Ui, text: String): TextView =
    fmText(context, ui, text, 11f, R.color.nyc_text_weak).apply {
        setPadding(ui.dp(16), ui.dp(8), ui.dp(16), ui.dp(8))
        gravity = Gravity.START
    }

fun fmToast(context: Context, message: String) {
    Toast.makeText(context, message, Toast.LENGTH_SHORT).show()
}
