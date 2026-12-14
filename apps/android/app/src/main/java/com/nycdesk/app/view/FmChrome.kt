package com.nycdesk.app.view

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import com.nycdesk.app.R

/**
 * 文件管理页的外壳条：标题栏、本机/被控端分段、路径条、进度条。
 *
 * 只负责「造控件 + 把状态写上去」，不持有文件状态；点击回调用可变属性注入，
 * 这样页面的 init 里可以先造控件再接线（回调引用页面自己的方法）。
 */
class FmChrome(private val context: android.content.Context, private val ui: Ui) {

    var onClose: () -> Unit = {}
    var onPickSide: (FmSide) -> Unit = {}
    var onUp: () -> Unit = {}
    var onRefresh: () -> Unit = {}
    var onCancelJob: () -> Unit = {}

    private val localTab = tab("本机")
    private val remoteTab = tab("被控端")
    private val pathText = TextView(context).apply {
        textSize = 11f
        setTextColor(ui.color(R.color.nyc_text_muted))
        maxLines = 1
    }
    private val jobText = TextView(context).apply {
        textSize = 11f
        setTextColor(ui.color(R.color.nyc_text))
    }
    private val jobBar = ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal).apply {
        max = 100
    }
    private val cancelButton = textButton("取消") { onCancelJob() }
    val jobRow: LinearLayout = buildJobRow()

    init {
        localTab.setOnClickListener { onPickSide(FmSide.LOCAL) }
        remoteTab.setOnClickListener { onPickSide(FmSide.REMOTE) }
    }

    fun titleBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(ui.color(R.color.nyc_surface))
            setPadding(ui.dp(12), 0, ui.dp(4), 0)
        }
        row.addView(TextView(context).apply {
            text = "文件管理"
            textSize = 15f
            setTextColor(ui.color(R.color.nyc_text))
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(textButton("关闭") { onClose() }.apply {
            contentDescription = "关闭文件管理"
        })
        return row
    }

    fun segmentBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(ui.dp(12), ui.dp(6), ui.dp(12), ui.dp(6))
        }
        row.addView(localTab, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
        row.addView(remoteTab, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
        return row
    }

    fun pathBar(): View {
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(12), 0, ui.dp(4), 0)
        }
        row.addView(pathText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(textButton("上一级") { onUp() })
        row.addView(textButton("刷新") { onRefresh() })
        return row
    }

    fun setSide(side: FmSide) {
        localTab.setTextColor(
            if (side == FmSide.LOCAL) ui.color(R.color.nyc_primary) else ui.color(R.color.nyc_text_muted),
        )
        remoteTab.setTextColor(
            if (side == FmSide.REMOTE) ui.color(R.color.nyc_primary) else ui.color(R.color.nyc_text_muted),
        )
    }

    fun setPath(text: String) {
        pathText.text = text
    }

    fun setJob(job: FmJob?) {
        if (job == null) {
            jobRow.visibility = View.GONE
            return
        }
        jobRow.visibility = View.VISIBLE
        jobText.text = job.label()
        val fraction = job.fraction
        if (job.running && fraction != null) {
            jobBar.isIndeterminate = false
            jobBar.progress = (fraction * 100).toInt()
        } else if (job.running) {
            jobBar.isIndeterminate = true
        }
        cancelButton.visibility = if (job.running) View.VISIBLE else View.GONE
    }

    private fun tab(label: String): TextView = TextView(context).apply {
        text = label
        gravity = Gravity.CENTER
        textSize = 13f
        setTypeface(typeface, android.graphics.Typeface.BOLD)
    }

    private fun textButton(label: String, onClick: () -> Unit): TextView = TextView(context).apply {
        text = label
        gravity = Gravity.CENTER
        textSize = 12f
        setTextColor(ui.color(R.color.nyc_primary))
        setPadding(ui.dp(8), ui.dp(10), ui.dp(8), ui.dp(10))
        setOnClickListener { onClick() }
    }

    private fun buildJobRow(): LinearLayout {
        val box = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(12), 0, ui.dp(4), 0)
        }
        row.addView(jobText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(cancelButton)
        box.addView(row)
        box.addView(jobBar, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(4)))
        box.visibility = View.GONE
        return box
    }
}
