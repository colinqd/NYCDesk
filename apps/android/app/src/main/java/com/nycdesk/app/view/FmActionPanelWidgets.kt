package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.widget.LinearLayout
import android.widget.TextView
import com.nycdesk.app.R

internal data class FmActionSpec(
    val label: String,
    val enabled: Boolean,
    val tone: FmButtonTone = FmButtonTone.SECONDARY,
)

internal fun fmAction(context: Context, ui: Ui, spec: FmActionSpec, onClick: () -> Unit): TextView =
    fmActionButton(
        context,
        ui,
        FmActionButtonSpec(spec.label, spec.enabled, spec.tone),
        onClick,
    ).apply {
        layoutParams = LinearLayout.LayoutParams(0, ui.dp(42), 1f).apply {
            marginStart = ui.dp(3)
            marginEnd = ui.dp(3)
        }
    }

internal fun fmActionRow(context: Context, ui: Ui): LinearLayout =
    LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(0, ui.dp(2), 0, ui.dp(2))
    }
