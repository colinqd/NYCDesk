package com.nycdesk.app.view

import android.content.Context
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.nycdesk.app.R

enum class FmButtonTone { PRIMARY, SECONDARY, DANGER }

data class FmActionButtonSpec(
    val label: String,
    val enabled: Boolean,
    val tone: FmButtonTone = FmButtonTone.SECONDARY,
)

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
    spec: FmActionButtonSpec,
    onClick: () -> Unit,
): TextView = fmText(
    context,
    ui,
    spec.label,
    12f,
    when (spec.tone) {
        FmButtonTone.PRIMARY -> R.color.nyc_primary
        FmButtonTone.SECONDARY -> R.color.nyc_text
        FmButtonTone.DANGER -> R.color.nyc_danger
    },
).apply {
    gravity = Gravity.CENTER
    minHeight = ui.dp(42)
    setPadding(ui.dp(10), ui.dp(8), ui.dp(10), ui.dp(8))
    isEnabled = spec.enabled
    alpha = if (spec.enabled) 1f else 0.42f
    background = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = ui.dp(9).toFloat()
        val fill = when (spec.tone) {
            FmButtonTone.PRIMARY -> ui.color(R.color.nyc_primary_soft)
            FmButtonTone.SECONDARY -> ui.color(R.color.nyc_surface)
            FmButtonTone.DANGER -> ui.color(R.color.nyc_danger)
        }
        setColor(if (spec.enabled) fill else ui.color(R.color.nyc_bg))
        setStroke(ui.dp(1), when (spec.tone) {
            FmButtonTone.PRIMARY -> ui.color(R.color.nyc_primary_soft)
            FmButtonTone.SECONDARY -> ui.color(R.color.nyc_border)
            FmButtonTone.DANGER -> ui.color(R.color.nyc_danger)
        })
    }
    setOnClickListener { if (spec.enabled) onClick() }
}

/** 路径栏/标题栏使用的紧凑按钮，与底部操作区保持同一色彩和触控规范。 */
fun fmChromeActionButton(
    context: Context,
    ui: Ui,
    label: String,
    onClick: () -> Unit,
): TextView = fmActionButton(
    context,
    ui,
    FmActionButtonSpec(label, enabled = true),
    onClick,
).apply {
    minHeight = ui.dp(40)
    minWidth = ui.dp(48)
    setPadding(ui.dp(8), ui.dp(7), ui.dp(8), ui.dp(7))
    background = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = ui.dp(10).toFloat()
        setColor(ui.color(R.color.nyc_surface))
        setStroke(ui.dp(1), ui.color(R.color.nyc_border))
    }
    setTextColor(ui.color(R.color.nyc_text_muted))
    layoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.WRAP_CONTENT,
        ViewGroup.LayoutParams.WRAP_CONTENT,
    ).apply { marginStart = ui.dp(5) }
}

fun fmHint(context: Context, ui: Ui, text: String): TextView =
    fmText(context, ui, text, 11f, R.color.nyc_text_muted).apply {
        setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(8))
        gravity = Gravity.START
    }
