package com.nycdesk.app.view

import android.content.Context
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.widget.TextView
import com.nycdesk.app.R

enum class FmButtonTone { PRIMARY, SECONDARY, DANGER }

/** 文件管理页的小型视觉基础组件：统一文字、按钮状态与圆角背景。 */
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
    tone: FmButtonTone = FmButtonTone.SECONDARY,
    onClick: () -> Unit,
): TextView = fmText(
    context,
    ui,
    label,
    12f,
    when (tone) {
        FmButtonTone.PRIMARY -> R.color.nyc_primary
        FmButtonTone.SECONDARY -> R.color.nyc_text
        FmButtonTone.DANGER -> R.color.nyc_danger
    },
).apply {
    gravity = Gravity.CENTER
    minHeight = ui.dp(42)
    setPadding(ui.dp(10), ui.dp(8), ui.dp(10), ui.dp(8))
    isEnabled = enabled
    alpha = if (enabled) 1f else 0.42f
    background = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = ui.dp(9).toFloat()
        val fill = when (tone) {
            FmButtonTone.PRIMARY -> ui.color(R.color.nyc_primary_soft)
            FmButtonTone.SECONDARY -> ui.color(R.color.nyc_surface)
            FmButtonTone.DANGER -> ui.color(R.color.nyc_danger)
        }
        setColor(if (enabled) fill else ui.color(R.color.nyc_bg))
        setStroke(ui.dp(1), when (tone) {
            FmButtonTone.PRIMARY -> ui.color(R.color.nyc_primary_soft)
            FmButtonTone.SECONDARY -> ui.color(R.color.nyc_border)
            FmButtonTone.DANGER -> ui.color(R.color.nyc_danger)
        })
    }
    setOnClickListener { if (enabled) onClick() }
}

fun fmHint(context: Context, ui: Ui, text: String): TextView =
    fmText(context, ui, text, 11f, R.color.nyc_text_muted).apply {
        setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(8))
        gravity = Gravity.START
    }
