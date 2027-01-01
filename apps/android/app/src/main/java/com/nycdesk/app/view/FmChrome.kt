package com.nycdesk.app.view

import com.nycdesk.app.files.FmJob
import com.nycdesk.app.files.FmSide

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

    companion object {
        /** 「发送文件」的按钮文字：页面与报告按同一个名字找它。 */
        const val SEND_FILE_LABEL = "发送文件"
    }


    var onClose: () -> Unit = {}
    var onPickSide: (FmSide) -> Unit = {}
    var onUp: () -> Unit = {}
    /** 回「存储位置」页（本机侧的根列表）：任何深度的目录里都能一步回到起点。 */
    var onHome: () -> Unit = {}
    var onRefresh: () -> Unit = {}
    var onCancelJob: () -> Unit = {}
    /** 「发送文件」：手机 → 电脑的那条路。2026-12-18 之前这条入口被删掉，面板成了死代码。 */
    var onSendFile: () -> Unit = {}
    /** 「授权目录」：打开系统 SAF 目录选择器（SD 卡/其它提供方目录）。 */
    var onAddSafTree: () -> Unit = {}

    private val localTab = tab("本机")
    private val remoteTab = tab("被控端")
    private val pathText = fmText(context, ui, "", 11f, R.color.nyc_text_muted).apply {
        maxLines = 1
    }
    private val jobText = fmText(context, ui, "", 11f, R.color.nyc_text)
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
        // 「发送文件」放在标题栏：它是这一页**唯一**的"往对面推东西"的动作，
        // 收进二级菜单等于让用户去猜（2026-12-18 用户现场：正式版上一次都传不了）。
        row.addView(textButton(SEND_FILE_LABEL) { onSendFile() }.apply {
            contentDescription = "发送文件：选一份本机文件发给对面的电脑"
        })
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
        row.addView(textButton("位置") { onHome() }.apply {
            contentDescription = "回到存储位置（本机侧的根列表）"
        })
        row.addView(textButton("上一级") { onUp() })
        row.addView(textButton("刷新") { onRefresh() })
        row.addView(textButton("授权目录") { onAddSafTree() })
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

    private fun tab(label: String): TextView =
        fmText(context, ui, label, 13f, R.color.nyc_text).apply {
            gravity = Gravity.CENTER
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        }

    private fun textButton(label: String, onClick: () -> Unit): TextView =
        fmActionButton(context, ui, label, enabled = true, onClick = onClick)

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
