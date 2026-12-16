package com.nycdesk.app.view

import android.content.Context
import android.widget.LinearLayout
import android.widget.TextView
import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.FmSelection
import com.nycdesk.app.files.FmSide
import java.io.File

/** 列表渲染与行交互隔离于页面外壳；搜索、排序、选区仍由同一份页面状态驱动。 */
internal class FmListPanel(
    private val context: Context,
    private val state: FmPageState,
    private val rows: FmListRenderer,
    private val headerBox: LinearLayout,
    private val listBox: LinearLayout,
    private val searchCount: TextView,
    private val remote: FmRemoteSource?,
    private val onSelectionChanged: () -> Unit,
    private val onOpenLocal: (File) -> Unit,
) {
    fun render() {
        rows.renderHeader(
            headerBox,
            state,
            onSort = { key ->
                state.sort = state.sort.toggled(key)
                render()
            },
            onToggleAll = {
                val visible = state.visibleNames
                val next = state.selection.names.toMutableSet()
                val allSelected = visible.isNotEmpty() && visible.all { it in next }
                if (allSelected) {
                    next.removeAll(visible.toSet())
                } else {
                    next.addAll(visible)
                }
                val anchor = if (next.isEmpty()) null else {
                    state.selection.anchor?.takeIf { it in next } ?: next.first()
                }
                state.selection = FmSelection(next, anchor)
                render()
                onSelectionChanged()
            },
        )
        rows.renderList(
            listBox,
            state,
            onRowTap = ::onRowTap,
            onToggle = ::onToggle,
            onLoadMore = { remote?.loadMore() },
        )
        val total = state.allEntries.size
        val visible = state.visibleEntries.size
        searchCount.text = if (state.query.isBlank()) {
            "${state.selection.count} 项已选"
        } else {
            "$visible/$total 项"
        }
    }

    private fun onRowTap(entry: com.nycdesk.app.files.FsEntry) {
        if (entry.isDir) {
            if (state.side == FmSide.LOCAL) {
                onOpenLocal(File(state.localDir, entry.name))
            } else {
                remote?.enter(entry.name)
            }
        } else {
            onToggle(entry)
        }
    }

    private fun onToggle(entry: com.nycdesk.app.files.FsEntry) {
        state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
        render()
        onSelectionChanged()
    }
}
