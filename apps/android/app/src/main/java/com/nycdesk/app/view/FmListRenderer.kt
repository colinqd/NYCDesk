package com.nycdesk.app.view

import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.TextView
import com.nycdesk.app.R
import com.nycdesk.app.files.FmActionButtonSpec
import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.FmSelection
import com.nycdesk.app.files.FmSide
import com.nycdesk.app.files.FmSort
import com.nycdesk.app.files.FmSortKey
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.files.fmModifiedLabel
import com.nycdesk.app.files.fmSizeLabel
import com.nycdesk.app.files.fmTypeLabel

/** 文件列表：目录优先、名称/大小/时间/类型、明确选中态与触控反馈。 */
@Suppress("TooManyFunctions") // Header, list state, row cells and empty/error states form one cohesive renderer.
class FmListRenderer(private val context: android.content.Context, private val ui: Ui) {

    fun renderHeader(
        box: LinearLayout,
        state: FmPageState,
        onSort: (FmSortKey) -> Unit,
        onToggleAll: () -> Unit,
    ) {
        box.removeAllViews()
        box.setPadding(ui.dp(10), 0, ui.dp(10), 0)
        box.background = rounded(R.color.nyc_surface, R.color.nyc_border, 10)
        val all = state.visibleEntries
        box.addView(CheckBox(context).apply {
            isChecked = all.isNotEmpty() && all.all { state.selection.contains(it.name) }
            contentDescription = "全选当前列表"
            buttonTintList = android.content.res.ColorStateList.valueOf(ui.color(R.color.nyc_primary))
            setOnClickListener { onToggleAll() }
        }, LinearLayout.LayoutParams(ui.dp(40), ViewGroup.LayoutParams.MATCH_PARENT))
        box.addView(sortCell(SortCellSpec("名称", FmSortKey.NAME, 1f), state.sort, onSort))
        box.addView(sortCell(SortCellSpec("大小", FmSortKey.SIZE, 0f, ui.dp(62)), state.sort, onSort))
        if (state.side == FmSide.LOCAL) {
            box.addView(sortCell(SortCellSpec("修改时间", FmSortKey.MODIFIED, 0f, ui.dp(82)), state.sort, onSort))
        }
        box.addView(sortCell(
            SortCellSpec("类型", FmSortKey.TYPE, 0f, if (state.side == FmSide.LOCAL) ui.dp(60) else ui.dp(78)),
            state.sort,
            onSort,
        ))
    }

    fun renderList(
        box: LinearLayout,
        state: FmPageState,
        onRowTap: (FsEntry) -> Unit,
        onToggle: (FsEntry) -> Unit,
        onLoadMore: () -> Unit,
    ) {
        box.removeAllViews()
        box.setPadding(ui.dp(10), ui.dp(6), ui.dp(10), ui.dp(8))
        if (renderUnavailableState(box, state)) return
        renderEntries(box, state, onRowTap, onToggle)
        renderLoadMore(box, state, onLoadMore)
    }

    /** 远端/本机目录的加载状态优先于空列表，避免把暂不可用显示成空目录。 */
    private fun renderUnavailableState(box: LinearLayout, state: FmPageState): Boolean {
        if (state.side == FmSide.LOCAL && state.localErrorText.isNotEmpty()) {
            box.addView(emptyState("无法读取此文件夹", state.localErrorText))
            return true
        }
        if (state.side != FmSide.REMOTE) return false

        val snapshot = state.remote
        if (!snapshot.available) {
            box.addView(emptyState("电脑文件暂不可用", snapshot.reason.ifEmpty { "请先连接被控端" }))
            return true
        }
        if (snapshot.loading) {
            val progress = android.widget.ProgressBar(context).apply { isIndeterminate = true }
            box.addView(progress, LinearLayout.LayoutParams(ui.dp(24), ui.dp(24)).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                topMargin = ui.dp(12)
                bottomMargin = ui.dp(8)
            })
            if (snapshot.entries.isEmpty()) {
                box.addView(hint("正在读取远端目录…"))
                return true
            }
        }
        if (snapshot.errorText.isNotEmpty()) {
            box.addView(hint(snapshot.errorText))
            if (snapshot.entries.isEmpty()) return true
        }
        return false
    }

    private fun renderEntries(
        box: LinearLayout,
        state: FmPageState,
        onRowTap: (FsEntry) -> Unit,
        onToggle: (FsEntry) -> Unit,
    ) {
        val entries = state.visibleEntries
        if (entries.isEmpty()) {
            val message = if (state.query.isNotBlank()) "没有找到匹配的文件" else "这个文件夹是空的"
            val subtitle = if (state.query.isNotBlank()) "换一个关键词试试" else "可以新建文件夹，或从手机选择文件上传"
            box.addView(emptyState(message, subtitle))
            return
        }
        entries.forEach { entry ->
            box.addView(row(entry, state.selection, state.side, onRowTap, onToggle))
            box.addView(View(context).apply {
                setBackgroundColor(ui.color(R.color.nyc_border))
            }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(1)))
        }
    }

    private fun renderLoadMore(box: LinearLayout, state: FmPageState, onLoadMore: () -> Unit) {
        if (state.side != FmSide.REMOTE || !state.remote.hasMore) return
        box.addView(fmActionButton(
            context,
            ui,
            FmActionButtonSpec(
                if (state.remote.loading) "正在加载…" else "加载更多文件",
                enabled = !state.remote.loading,
            ),
        ) {
            onLoadMore()
        }.apply {
            setPadding(ui.dp(12), ui.dp(10), ui.dp(12), ui.dp(10))
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(44)).apply {
                topMargin = ui.dp(8)
            }
            background = rounded(R.color.nyc_primary_soft, R.color.nyc_primary_soft, 10)
        })
    }

    private data class SortCellSpec(
        val label: String,
        val key: FmSortKey,
        val weight: Float,
        val width: Int = 0,
    )

    private fun sortCell(spec: SortCellSpec, sort: FmSort, onSort: (FmSortKey) -> Unit): TextView =
        TextView(context).apply {
            val active = sort.key == spec.key
            val arrow = if (!active) "" else if (sort.ascending) " ↑" else " ↓"
            text = spec.label + arrow
            textSize = if (spec.key == FmSortKey.MODIFIED) 9f else 10f
            typeface = if (active) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
            gravity = Gravity.CENTER_VERTICAL
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(ui.dp(2), 0, ui.dp(2), 0)
            setTextColor(if (active) ui.color(R.color.nyc_primary) else ui.color(R.color.nyc_text_muted))
            layoutParams = if (spec.width > 0) {
                LinearLayout.LayoutParams(spec.width, ViewGroup.LayoutParams.MATCH_PARENT)
            } else {
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, spec.weight)
            }
            isClickable = true
            isFocusable = true
            setOnClickListener { onSort(spec.key) }
        }

    private fun row(
        entry: FsEntry,
        selection: FmSelection,
        side: FmSide,
        onRowTap: (FsEntry) -> Unit,
        onToggle: (FsEntry) -> Unit,
    ): View {
        val selected = selection.contains(entry.name)
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(ui.dp(2), ui.dp(5), ui.dp(2), ui.dp(5))
            background = rounded(
                if (selected) R.color.nyc_primary_soft else R.color.nyc_surface,
                if (selected) R.color.nyc_primary_soft else R.color.nyc_surface,
                8,
            )
            minimumHeight = ui.dp(58)
            isClickable = true
            isFocusable = true
            setOnClickListener { onRowTap(entry) }
            setOnLongClickListener {
                onToggle(entry)
                true
            }
            contentDescription = (if (entry.isDir) "文件夹 " else "文件 ") + entry.name
        }
        row.addView(CheckBox(context).apply {
            isChecked = selected
            contentDescription = "选择 ${entry.name}"
            buttonTintList = android.content.res.ColorStateList.valueOf(
                ui.color(if (selected) R.color.nyc_primary else R.color.nyc_text_muted),
            )
            setOnClickListener { onToggle(entry) }
        }, LinearLayout.LayoutParams(ui.dp(38), ViewGroup.LayoutParams.MATCH_PARENT))

        row.addView(TextView(context).apply {
            text = if (entry.isDir) "▰" else "▤"
            textSize = 20f
            gravity = Gravity.CENTER
            setTextColor(ui.color(if (entry.isDir) R.color.nyc_warning else R.color.nyc_primary))
            background = rounded(R.color.nyc_bg, R.color.nyc_bg, 9)
        }, LinearLayout.LayoutParams(ui.dp(32), ui.dp(32)).apply { marginEnd = ui.dp(8) })

        row.addView(TextView(context).apply {
            text = entry.name
            textSize = 12f
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            setTextColor(ui.color(R.color.nyc_text))
            gravity = Gravity.CENTER_VERTICAL
            typeface = Typeface.DEFAULT_BOLD
        }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))

        row.addView(cell(fmSizeLabel(entry), 9f, ui.dp(62)))
        if (side == FmSide.LOCAL) {
            row.addView(cell(fmModifiedLabel(entry.modifiedMs), 8f, ui.dp(82)))
        }
        row.addView(cell(fmTypeLabel(entry), 9f, ui.dp(if (side == FmSide.LOCAL) 60 else 78)))
        return row
    }

    private fun cell(text: String, size: Float, width: Int): TextView =
        fmText(context, ui, text, size, R.color.nyc_text_muted).apply {
            gravity = Gravity.CENTER_VERTICAL or Gravity.END
            maxLines = 2
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(width, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = ui.dp(2)
            }
        }

    private fun emptyState(title: String, subtitle: String): View =
        LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setPadding(ui.dp(20), ui.dp(30), ui.dp(20), ui.dp(30))
            addView(TextView(context).apply {
                text = "▤"
                textSize = 30f
                gravity = Gravity.CENTER
                setTextColor(ui.color(R.color.nyc_text_weak))
            })
            addView(fmText(context, ui, title, 14f, R.color.nyc_text).apply {
                gravity = Gravity.CENTER
                typeface = Typeface.DEFAULT_BOLD
                setPadding(0, ui.dp(8), 0, ui.dp(4))
            })
            addView(fmHint(context, ui, subtitle).apply { gravity = Gravity.CENTER })
        }

    private fun hint(text: String): TextView = fmHint(context, ui, text).apply {
        background = rounded(R.color.nyc_warning, R.color.nyc_warning, 8)
    }

    private fun rounded(fill: Int, stroke: Int, radius: Int): GradientDrawable =
        GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = ui.dp(radius).toFloat()
            setColor(ui.color(fill))
            setStroke(ui.dp(1), ui.color(stroke))
        }
}
