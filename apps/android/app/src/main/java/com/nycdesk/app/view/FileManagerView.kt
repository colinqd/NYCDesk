package com.nycdesk.app.view

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Toast
import com.nycdesk.app.R
import java.io.File

/** 被控端目录的只读快照（由会话侧的 RemoteFileBrowser 推上来）。 */
data class FmRemoteSnapshot(
    val path: String = ".",
    val root: String = "",
    val entries: List<FsEntry> = emptyList(),
    val loading: Boolean = false,
    val errorText: String = "",
    val available: Boolean = true,
    val reason: String = "",
    val hasMore: Boolean = false,
)

/**
 * 被控端那一侧：浏览（`file_list` 已接入）+ 写操作（跨机复制/删除等，等待能力层 NYCD-264）。
 *
 * 拆成接口的理由与桌面端相同：页面只认「现在能不能列出 / 能不能写」这两个事实，
 * 不直接见协议；能力层落地时换一个实现，页面不用改。
 */
interface FmRemoteSource {
    fun snapshot(): FmRemoteSnapshot
    fun start()
    fun enter(name: String)
    fun up()
    fun refresh()
    fun loadMore() {}

    val opsAvailable: Boolean
        get() = false
    val opsReason: String
        get() = "当前没有可用的远端文件操作通道"

    fun makeDirectory(path: String, callback: (String?) -> Unit) = callback(opsReason)
    fun delete(path: String, recursive: Boolean, callback: (String?) -> Unit) = callback(opsReason)
    fun rename(path: String, name: String, callback: (String?) -> Unit) = callback(opsReason)
    fun move(from: String, to: String, callback: (String?) -> Unit) = callback(opsReason)
    fun download(path: String): Boolean = false
    fun pickUpload(targetDir: String) {}
}

/**
 * 文件管理全屏页（手机没有「独立窗口」这个概念，所以是盖住控制页的一整页）。
 *
 * 与桌面端的两栏不同：手机竖屏放不下两栏，用顶部分段切换「本机 / 被控端」，一次只显示一侧。
 * **语义不变**：目录在前、可排序、多选、批量动作、进度与冲突。
 *
 * 这一层只做「接线 + 导航」：外壳条在 [FmChrome]、列表在 [FmListRenderer]、
 * 对话框在 [FmDialogs]、批量动作在 [FmActions]、状态在 [FmPageState]。
 * 本机侧的动作可以真的跑；被控端侧只有浏览可用 —— 远端写操作要协议，
 * 没接入时按钮是灰的 + 一句原因，不是「按下去弹异常」。
 */
class FileManagerView(
    context: Context,
    private val ui: Ui,
    private val store: LocalFileStore,
    localRoot: File,
    private val remote: FmRemoteSource? = null,
    private val onClose: () -> Unit,
) : LinearLayout(context) {

    private val state = FmPageState(localRoot)
    private val chrome = FmChrome(context, ui)
    private val rows = FmListRenderer(context, ui)
    private val dialogs = FmDialogs(context, ui)
    private val main = Handler(Looper.getMainLooper())
    private val actions = FmActions(
        state = state,
        store = store,
        dialogs = dialogs,
        main = main,
        onStateChanged = { renderChrome() },
        onLocalReload = { openLocal(state.localDir) },
    )
    private val headerBox = LinearLayout(context).apply {
        orientation = HORIZONTAL
        setBackgroundColor(ui.color(R.color.nyc_border))
    }
    private val listBox = LinearLayout(context).apply { orientation = VERTICAL }
    private val actionsBox = LinearLayout(context).apply {
        orientation = VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_surface))
    }

    init {
        this.orientation = VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_bg))
        chrome.onClose = { onClose() }
        chrome.onPickSide = { switchSide(it) }
        chrome.onUp = { navigate(refresh = false) }
        chrome.onRefresh = { navigate(refresh = true) }
        chrome.onCancelJob = { actions.cancel() }
        addView(chrome.titleBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_touch)))
        addView(chrome.segmentBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_touch)))
        addView(chrome.pathBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_touch)))
        addView(headerBox, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_touch)))
        addView(
            ScrollView(context).apply {
                isFillViewport = true
                addView(listBox, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            },
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f),
        )
        addView(chrome.jobRow, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(actionsBox, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        openLocal(state.localRoot)
    }

    /** 会话读线程推上来的远端快照（Activity 已切回主线程）。 */
    fun onRemoteSnapshot(snapshot: FmRemoteSnapshot) {
        state.remote = snapshot
        if (state.side == FmSide.REMOTE) {
            renderAll()
        }
    }

    private fun switchSide(next: FmSide) {
        if (state.side == next) return
        state.side = next
        state.selection = FmSelection()
        if (next == FmSide.REMOTE && !state.remoteStarted) {
            state.remoteStarted = true
            remote?.start()
            state.remote = remote?.snapshot()
                ?: FmRemoteSnapshot(available = false, reason = "当前没有会话：先连上被控端再浏览对方文件")
        }
        renderAll()
    }

    private fun openLocal(dir: File) {
        state.localDir = dir
        state.localEntries = runCatching { store.list(dir) }.getOrElse { emptyList() }
        state.selection = state.selection.retained(state.localEntries.map { it.name })
        renderAll()
    }

    /** 上一级 / 刷新共用一条导航（两者只差「去哪」这一件事，拆两个函数只是多一份分支）。 */
    private fun navigate(refresh: Boolean) {
        if (state.side == FmSide.REMOTE) {
            if (refresh) remote?.refresh() else remote?.up()
            return
        }
        if (refresh) {
            openLocal(state.localDir)
            return
        }
        val parent = state.localDir.parentFile ?: return
        if (parent != state.localDir) openLocal(parent)
    }

    private fun renderAll() {
        chrome.setSide(state.side)
        rows.renderHeader(headerBox, state, onSort = { key ->
            state.sort = state.sort.toggled(key)
            renderAll()
        }, onToggleAll = {
            state.selection = if (state.selection.count >= state.visibleEntries.size && state.visibleNames.isNotEmpty()) {
                state.selection.cleared()
            } else {
                state.selection.all(state.visibleNames)
            }
            renderAll()
        })
        rows.renderList(listBox, state, onRowTap = { onRowTap(it) }, onToggle = { onToggle(it) })
        renderChrome()
        renderActions()
    }

    private fun renderChrome() {
        chrome.setPath(
            when {
                state.side == FmSide.LOCAL -> state.currentPath
                !state.remote.available -> state.remote.reason
                state.remote.root.isEmpty() -> "根"
                state.remote.path == "." -> state.remote.root
                else -> state.remote.root + "/" + state.remote.path
            },
        )
        chrome.setJob(state.job)
    }

    private fun renderActions() {
        actionsBox.removeAllViews()
        val selected = state.selectedEntries
        val local = state.side == FmSide.LOCAL && !state.busy
        val row1 = LinearLayout(context).apply { orientation = HORIZONTAL }
        row1.addView(
            fmActionButton(context, ui, "复制到…", local && selected.isNotEmpty()) {
                dialogs.promptCopyTarget(state.currentPath) { target -> actions.copySelection(target) }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        row1.addView(
            fmActionButton(context, ui, "删除", local && selected.isNotEmpty()) {
                dialogs.confirmDelete(
                    selected.size,
                    selected.count { it.isDir },
                ) { actions.deleteSelection() }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        val row2 = LinearLayout(context).apply { orientation = HORIZONTAL }
        row2.addView(
            fmActionButton(context, ui, "新建文件夹", local) {
                dialogs.promptNewFolder { name ->
                    val error = runCatching { store.makeDirectory(state.localDir, name) }.exceptionOrNull()
                    if (error == null) openLocal(state.localDir) else toast(fmDescribeError(error))
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        row2.addView(
            fmActionButton(context, ui, "重命名", local && selected.size == 1) {
                val item = selected.single()
                dialogs.promptRename(item.name) { name ->
                    val error = runCatching { store.rename(File(state.localDir, item.name), name) }.exceptionOrNull()
                    if (error == null) openLocal(state.localDir) else toast(fmDescribeError(error))
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        actionsBox.addView(row1)
        actionsBox.addView(row2)
        if (state.side == FmSide.REMOTE) {
            actionsBox.addView(fmHint(context, ui, "移动到对侧 / 删除远端 / 跨机复制：${remote?.opsReason ?: "被控端写操作还没有接入"}"))
        }
    }

    private fun onRowTap(entry: FsEntry) {
        if (entry.isDir) {
            if (state.side == FmSide.LOCAL) openLocal(File(state.localDir, entry.name)) else remote?.enter(entry.name)
            return
        }
        onToggle(entry)
    }

    private fun onToggle(entry: FsEntry) {
        state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
        renderAll()
    }

    private fun toast(message: String) {
        Toast.makeText(context, message, Toast.LENGTH_SHORT).show()
    }

}
