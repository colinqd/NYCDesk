package com.nycdesk.app.view

import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.FmSide
import com.nycdesk.app.files.FmSort
import com.nycdesk.app.files.FmSortKey
import com.nycdesk.app.files.FmSelection
import com.nycdesk.app.files.fmRootNote
import com.nycdesk.app.files.fmSizeLabel
import com.nycdesk.app.files.fmTypeLabel
import com.nycdesk.app.files.FsEntry

import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.TextView
import com.nycdesk.app.R

/**
 * 文件列表的两块：可排序的表头 + 每一行。
 *
 * 单独成类是为了让「怎么画一行」与「页面怎么导航/怎么跑动作」互不纠缠；
 * 状态全部从 [FmPageState] 读，点击回调用参数传入。
 */
class FmListRenderer(private val context: android.content.Context, private val ui: Ui) {

    fun renderHeader(
        box: LinearLayout,
        state: FmPageState,
        onSort: (FmSortKey) -> Unit,
        onToggleAll: () -> Unit,
    ) {
        box.removeAllViews()
        if (state.side == FmSide.LOCAL && state.atRootList) {
            // 根列表页没有「全选」这回事：那些行是位置，不是要拿来删的文件。
            box.addView(fmText(context, ui, "本机存储位置", 11f, R.color.nyc_text_muted).apply {
                gravity = Gravity.CENTER_VERTICAL
                setPadding(ui.dp(12), 0, 0, 0)
            }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
            return
        }
        val all = state.visibleEntries
        val allSelected = all.isNotEmpty() && state.selection.count >= all.size
        box.addView(CheckBox(context).apply {
            isChecked = allSelected
            contentDescription = "全选当前列表"
            setOnClickListener { onToggleAll() }
        }, LinearLayout.LayoutParams(ui.dp(44), ViewGroup.LayoutParams.MATCH_PARENT))
        box.addView(sortCell("名称", FmSortKey.NAME, state.sort, onSort, 1.4f))
        box.addView(sortCell("大小", FmSortKey.SIZE, state.sort, onSort, 0.7f))
        box.addView(sortCell("类型", FmSortKey.TYPE, state.sort, onSort, 0.9f))
    }

    /**
     * 「存储位置」：本机侧的根列表。
     *
     * 为什么要有这一页：手机没有「此电脑」，一个应用能看见的存储位置有好几个
     * （整机 / 下载 / 文档 / 图片 / 相机 / 应用目录），其中有些要系统授权才能列举。
     * 把它们列出来，用户才知道从哪里开始；读不到的那几条当场说明要授权，
     * 而不是让他点进一个永远空的目录。
     */
    fun renderRoots(box: LinearLayout, roots: List<FmRoot>, onPick: (FmRoot) -> Unit) {
        box.removeAllViews()
        if (roots.isEmpty()) {
            box.addView(hint("这台设备上没有可用的存储位置"))
            return
        }
        for (root in roots) {
            val row = LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(8))
                minimumHeight = ui.px(R.dimen.nyc_touch)
                isClickable = true
                isFocusable = true
                contentDescription = if (root.readable) "进入 ${root.label}" else "${root.label}（需要授权）"
                setOnClickListener { onPick(root) }
            }
            row.addView(fmText(context, ui, root.label, 14f, R.color.nyc_text).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            row.addView(fmText(context, ui, fmRootNote(root), 11f, R.color.nyc_text_muted).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.MIDDLE
            }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            box.addView(row)
        }
    }

    fun renderList(
        box: LinearLayout,
        state: FmPageState,
        onRowTap: (FsEntry) -> Unit,
        onToggle: (FsEntry) -> Unit,
    ) {
        box.removeAllViews()
        if (state.side == FmSide.REMOTE) {
            val snapshot = state.remote
            if (!snapshot.available) {
                box.addView(hint(snapshot.reason.ifEmpty { "被控端还不可用" }))
                return
            }
            if (snapshot.errorText.isNotEmpty()) {
                box.addView(hint(snapshot.errorText))
                return
            }
            if (snapshot.loading && snapshot.entries.isEmpty()) {
                box.addView(hint("正在读取远端目录…"))
                return
            }
        }
        if (state.side == FmSide.LOCAL && state.localError.isNotEmpty()) {
            box.addView(hint(state.localError))
            return
        }
        val all = state.visibleEntries
        if (all.isEmpty()) {
            box.addView(hint("这个目录是空的"))
            return
        }
        for (entry in all) {
            box.addView(row(entry, state.selection, onRowTap, onToggle))
        }
    }

    private fun sortCell(
        label: String,
        key: FmSortKey,
        sort: FmSort,
        onSort: (FmSortKey) -> Unit,
        weight: Float,
    ): TextView = TextView(context).apply {
        val active = sort.key == key
        val arrow = if (!active) "" else if (sort.ascending) " ▲" else " ▼"
        text = label + arrow
        textSize = 11f
        gravity = Gravity.CENTER_VERTICAL
        setPadding(ui.dp(2), 0, 0, 0)
        setTextColor(if (active) ui.color(R.color.nyc_primary) else ui.color(R.color.nyc_text_muted))
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, weight)
        setOnClickListener { onSort(key) }
    }

    private fun row(
        entry: FsEntry,
        selection: FmSelection,
        onRowTap: (FsEntry) -> Unit,
        onToggle: (FsEntry) -> Unit,
    ): View {
        val selected = selection.contains(entry.name)
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(4), 0, ui.dp(8), 0)
            setBackgroundColor(
                if (selected) ui.color(R.color.nyc_primary_soft) else ui.color(R.color.nyc_surface),
            )
            minimumHeight = ui.px(R.dimen.nyc_touch)
            setOnClickListener { onRowTap(entry) }
        }
        row.addView(CheckBox(context).apply {
            isChecked = selected
            contentDescription = "选择 ${entry.name}"
            setOnClickListener { onToggle(entry) }
        }, LinearLayout.LayoutParams(ui.dp(44), ViewGroup.LayoutParams.MATCH_PARENT))
        row.addView(TextView(context).apply {
            text = (if (entry.isDir) "📁 " else "📄 ") + entry.name
            textSize = 12f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setTextColor(ui.color(R.color.nyc_text))
        }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.4f))
        row.addView(cell(fmSizeLabel(entry), 0.7f))
        row.addView(cell(fmTypeLabel(entry), 0.9f))
        return row
    }

    private fun cell(text: String, weight: Float): TextView =
        fmText(context, ui, text, 11f, R.color.nyc_text_muted).apply {
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, weight)
        }

    private fun hint(text: String): TextView = fmHint(context, ui, text)
}
