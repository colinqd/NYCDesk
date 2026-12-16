package com.nycdesk.app.view

import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import com.nycdesk.app.R

/** 文件管理器顶部导航、路径栏和批量任务反馈。 */
class FmChrome(private val context: android.content.Context, private val ui: Ui) {

    var onClose: () -> Unit = {}
    var onPickSide: (FmSide) -> Unit = {}
    var onUp: () -> Unit = {}
    var onRefresh: () -> Unit = {}
    var onCancelJob: () -> Unit = {}

    private val localTab = tab("本机目录")
    private val remoteTab = tab("远端电脑")
    private val pathText = fmText(context, ui, "", 11f, R.color.nyc_text).apply {
        maxLines = 1
        ellipsize = android.text.TextUtils.TruncateAt.MIDDLE
    }
    private val jobText = fmText(context, ui, "", 11f, R.color.nyc_text)
    private val jobBar = ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal).apply {
        max = 100
        progressTintList = android.content.res.ColorStateList.valueOf(ui.color(R.color.nyc_primary))
    }
    private val upButton = actionButton("上一级") { onUp() }.apply {
        contentDescription = "进入上一级文件夹"
    }
    private val refreshButton = actionButton("刷新") { onRefresh() }.apply {
        contentDescription = "刷新当前文件夹"
    }
    private val cancelButton = actionButton("取消") { onCancelJob() }
    val jobRow: LinearLayout = buildJobRow()

    init {
        localTab.setOnClickListener { onPickSide(FmSide.LOCAL) }
        remoteTab.setOnClickListener { onPickSide(FmSide.REMOTE) }
    }

    fun titleBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(16), ui.dp(4), ui.dp(8), ui.dp(4))
            setBackgroundColor(ui.color(R.color.nyc_surface))
        }
        val heading = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        heading.addView(TextView(context).apply {
            text = "文件管理"
            textSize = 17f
            setTypeface(typeface, Typeface.BOLD)
            setTextColor(ui.color(R.color.nyc_text))
        })
        heading.addView(fmText(context, ui, "管理本机可访问目录与远端电脑文件", 10f, R.color.nyc_text_muted))
        row.addView(heading, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(actionButton("完成") { onClose() }.apply {
            contentDescription = "关闭文件管理并返回控制页"
            background = rounded(R.color.nyc_primary_soft, R.color.nyc_primary_soft)
            setTextColor(ui.color(R.color.nyc_primary))
        })
        return row
    }

    fun segmentBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(8))
            background = rounded(R.color.nyc_surface, R.color.nyc_surface)
        }
        row.addView(localTab, LinearLayout.LayoutParams(0, ui.dp(40), 1f))
        row.addView(remoteTab, LinearLayout.LayoutParams(0, ui.dp(40), 1f))
        return LinearLayout(context).apply {
            setPadding(ui.dp(12), 0, ui.dp(12), ui.dp(6))
            addView(row)
        }
    }

    fun pathBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(12), ui.dp(4), ui.dp(12), ui.dp(8))
        }
        val pathBox = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(10), ui.dp(8), ui.dp(10), ui.dp(8))
            background = rounded(R.color.nyc_surface, R.color.nyc_border)
        }
        pathBox.addView(fmText(context, ui, "⌖", 15f, R.color.nyc_primary).apply {
            setPadding(0, 0, ui.dp(8), 0)
        })
        pathBox.addView(pathText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(pathBox, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(upButton)
        row.addView(refreshButton)
        return row
    }

    fun setSide(side: FmSide) {
        styleTab(localTab, side == FmSide.LOCAL)
        styleTab(remoteTab, side == FmSide.REMOTE)
    }

    fun setPath(text: String, canUp: Boolean, canRefresh: Boolean = true) {
        pathText.text = text
        upButton.isEnabled = canUp
        upButton.alpha = if (canUp) 1f else 0.38f
        refreshButton.isEnabled = canRefresh
        refreshButton.alpha = if (canRefresh) 1f else 0.38f
    }

    fun setJob(job: FmJob?) {
        if (job == null) {
            jobRow.visibility = View.GONE
            return
        }
        jobRow.visibility = View.VISIBLE
        jobText.text = job.label()
        if (job.running) {
            val fraction = job.fraction
            jobBar.isIndeterminate = fraction == null
            if (fraction != null) jobBar.progress = (fraction * 100).toInt()
        } else {
            jobBar.isIndeterminate = false
            jobBar.progress = 100
        }
        cancelButton.visibility = if (job.running) View.VISIBLE else View.GONE
    }

    private fun tab(label: String): TextView =
        fmText(context, ui, label, 13f, R.color.nyc_text_muted).apply {
            gravity = Gravity.CENTER
            typeface = Typeface.DEFAULT_BOLD
            isClickable = true
            isFocusable = true
            setPadding(ui.dp(8), 0, ui.dp(8), 0)
        }

    private fun styleTab(tab: TextView, selected: Boolean) {
        tab.background = rounded(
            if (selected) R.color.nyc_primary else R.color.nyc_surface,
            if (selected) R.color.nyc_primary else R.color.nyc_surface,
        )
        tab.setTextColor(ui.color(if (selected) R.color.nyc_surface else R.color.nyc_text_muted))
        tab.isSelected = selected
        tab.contentDescription = tab.text.toString() + if (selected) "，当前选中" else "，切换到此位置"
    }

    private fun actionButton(label: String, onClick: () -> Unit): TextView =
        fmActionButton(context, ui, label, enabled = true, onClick = onClick).apply {
            minHeight = ui.dp(40)
            minWidth = ui.dp(48)
            setPadding(ui.dp(8), ui.dp(7), ui.dp(8), ui.dp(7))
            background = rounded(R.color.nyc_surface, R.color.nyc_border)
            setTextColor(ui.color(R.color.nyc_text_muted))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { marginStart = ui.dp(5) }
        }

    private fun buildJobRow(): LinearLayout {
        val box = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(ui.dp(14), ui.dp(8), ui.dp(14), ui.dp(8))
            background = rounded(R.color.nyc_primary_soft, R.color.nyc_primary_soft)
        }
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        row.addView(jobText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(cancelButton)
        box.addView(row)
        box.addView(jobBar, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(4)).apply {
            topMargin = ui.dp(8)
        })
        box.visibility = View.GONE
        return box
    }

    private fun rounded(fill: Int, stroke: Int): GradientDrawable =
        GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = ui.dp(10).toFloat()
            setColor(ui.color(fill))
            setStroke(ui.dp(1), ui.color(stroke))
        }
}
