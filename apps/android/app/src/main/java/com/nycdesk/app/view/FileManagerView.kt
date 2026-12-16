package com.nycdesk.app.view

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.R
import com.nycdesk.app.files.FmActions
import com.nycdesk.app.files.FmFailure
import com.nycdesk.app.files.FmJob
import com.nycdesk.app.files.FmKind
import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.FmRemoteMutation
import com.nycdesk.app.files.FmRemoteSnapshot
import com.nycdesk.app.files.FmSide
import com.nycdesk.app.files.FmSummary
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.files.fmCanonicalPath
import com.nycdesk.app.files.fmDescribeError
import com.nycdesk.app.net.FileTransferSnapshot
import java.io.File
import java.util.concurrent.Executor

/** Android 文件管理页与远端会话之间的窄接口；界面不直接依赖消息协议。 */
interface FmRemoteSource {
    fun snapshot(): FmRemoteSnapshot
    fun start()
    fun enter(name: String)
    fun up()
    fun refresh()
    fun loadMore() {}

    val opsAvailable: Boolean get() = false
    val opsReason: String get() = "当前没有可用的远端文件操作通道"

    fun mutate(mutation: FmRemoteMutation, callback: (String?) -> Unit) = callback(opsReason)
    fun download(path: String): Boolean = false
    fun pickUpload(targetDir: String) {}
}

/**
 * Android 全屏文件管理器。
 *
 * 手机端采用「本机 / 被控端」分段而非双栏；每侧独立保存路径、排序、选区与搜索条件。
 * 底部动作栏固定，文件列表独立滚动；批量操作、冲突决策、永久删除和传输状态均在当前页反馈。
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
    private var latestTransferSnapshot = FileTransferSnapshot()
    private var remoteGeneration = 0L

    private val searchInput = EditText(context).apply {
        hint = "搜索当前文件夹"
        isSingleLine = true
        textSize = 13f
        setTextColor(ui.color(R.color.nyc_text))
        setHintTextColor(ui.color(R.color.nyc_text_weak))
        background = context.getDrawable(R.drawable.bg_field)
        setPadding(ui.dp(12), ui.dp(7), ui.dp(12), ui.dp(7))
        contentDescription = "搜索当前文件夹中的文件"
    }
    private val searchCount = fmText(context, ui, "", 10f, R.color.nyc_text_muted)
    private val headerBox = LinearLayout(context).apply { orientation = HORIZONTAL }
    private val listBox = LinearLayout(context).apply { orientation = VERTICAL }
    private val actionsBox = LinearLayout(context).apply {
        orientation = VERTICAL
        setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(10))
        setBackgroundColor(ui.color(R.color.nyc_surface))
    }
    private val transferBox = LinearLayout(context).apply {
        orientation = VERTICAL
        setPadding(ui.dp(12), ui.dp(4), ui.dp(12), ui.dp(4))
        setBackgroundColor(ui.color(R.color.nyc_surface))
    }

    private val actions = FmActions(
        state = state,
        store = store,
        mainExecutor = Executor { command -> main.post(command) },
        chooseConflict = { name -> dialogs.chooseConflict(name, main) },
        onStateChanged = { renderChrome(); actionPanel.render() },
        onLocalReload = { openLocal(state.localDir) },
    )
    private val actionPanel = ActionPanel()
    private val listPanel = ListPanel()
    private val transferPanel = FmTransferPanel(context, ui)

    init {
        orientation = VERTICAL
        setBackgroundColor(ui.color(R.color.nyc_bg))
        chrome.onClose = onClose
        chrome.onPickSide = { switchSide(it) }
        chrome.onUp = { navigate(refresh = false) }
        chrome.onRefresh = { navigate(refresh = true) }
        chrome.onCancelJob = { cancelCurrentJob() }

        addView(chrome.titleBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(58)))
        addView(chrome.segmentBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(54)))
        addView(buildSearchBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(50)))
        addView(chrome.pathBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(52)))
        addView(headerBox, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.dp(40)))
        addView(
            ScrollView(context).apply {
                isFillViewport = true
                addView(listBox, ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                ))
            },
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f),
        )
        addView(transferBox, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(chrome.jobRow, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(actionsBox, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        searchInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                state.query = s?.toString().orEmpty()
                listPanel.render()
            }
            override fun afterTextChanged(s: Editable?) = Unit
        })
        openLocal(state.localRoot)
    }

    /** 会话侧推送远端目录快照；包括分页和迟到应答处理后的完整列表。 */
    fun onRemoteSnapshot(snapshot: FmRemoteSnapshot) {
        if (state.remote.path != snapshot.path) state.remoteSelection = FmSelection()
        state.remote = snapshot
        state.remoteSelection = state.remoteSelection.retained(snapshot.entries.map { it.name })
        if (!snapshot.available) {
            remoteGeneration++
            state.remoteStarted = false
            if (state.remoteBusy) {
                state.cancelled = true
                state.remoteBusy = false
                state.job = null
            }
            state.remoteSelection = FmSelection()
        } else if (state.side == FmSide.REMOTE && !state.remoteStarted) {
            state.remoteStarted = true
            remote?.start()
        }
        if (state.side == FmSide.REMOTE) renderAll()
    }

    /** 会话断开时清理远端执行态；本机目录、搜索与选择仍保留。 */
    fun onSessionEnded() {
        remoteGeneration++
        if (state.remoteBusy) {
            state.cancelled = true
            state.remoteBusy = false
            state.job = null
        }
        state.remoteStarted = false
        state.remote = FmRemoteSnapshot(
            available = false,
            reason = "会话已结束：重新连接电脑后可继续管理远端文件",
        )
        state.remoteSelection = FmSelection()
        if (state.side == FmSide.REMOTE) renderAll()
    }

    /** 上传/下载控制器的进度状态。 */
    fun onTransferSnapshot(snapshot: FileTransferSnapshot) {
        val wasBusy = latestTransferSnapshot.activeCount > 0
        latestTransferSnapshot = snapshot
        transferPanel.render(transferBox, snapshot)
        if (wasBusy != (snapshot.activeCount > 0) && state.side == FmSide.REMOTE) {
            actionPanel.render()
        }
    }

    private fun buildSearchBar(): View = LinearLayout(context).apply {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(ui.dp(12), ui.dp(3), ui.dp(12), ui.dp(5))
        addView(TextView(context).apply {
            text = "⌕"
            textSize = 22f
            gravity = Gravity.CENTER
            setTextColor(ui.color(R.color.nyc_text_muted))
        }, LayoutParams(ui.dp(30), ViewGroup.LayoutParams.MATCH_PARENT))
        addView(searchInput, LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
        addView(searchCount, LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            marginStart = ui.dp(8)
        })
    }

    private fun switchSide(next: FmSide) {
        if (state.side == next) return
        if (state.busy) {
            Toast.makeText(context, "文件操作正在进行，完成或取消后再切换", Toast.LENGTH_SHORT).show()
            return
        }
        state.side = next
        state.notice = ""
        searchInput.setText(state.query)
        if (next == FmSide.REMOTE && !state.remoteStarted) {
            state.remoteStarted = true
            remote?.start()
            state.remote = remote?.snapshot()
                ?: FmRemoteSnapshot(available = false, reason = "当前没有会话：先连接被控端")
        }
        renderAll()
    }

    private fun openLocal(directory: File) {
        val targetPath = fmCanonicalPath(directory)
        val rootPath = fmCanonicalPath(state.localRoot)
        if (targetPath != rootPath && !targetPath.startsWith(rootPath + File.separator)) {
            state.notice = "出于安全限制，不能离开 NYCDesk 可访问的本机目录"
            renderAll()
            return
        }
        if (fmCanonicalPath(state.localDir) != targetPath) state.localSelection = FmSelection()
        state.localDir = directory
        val result = runCatching { store.list(directory) }
        state.localEntries = result.getOrElse { emptyList() }
        state.localErrorText = result.exceptionOrNull()?.let(::fmDescribeError).orEmpty()
        state.localSelection = state.localSelection.retained(state.localEntries.map { it.name })
        if (state.localErrorText.isNotEmpty()) state.notice = ""
        renderAll()
    }

    private fun navigate(refresh: Boolean) {
        if (state.busy) {
            Toast.makeText(context, "文件操作正在进行，完成或取消后再导航", Toast.LENGTH_SHORT).show()
            return
        }
        state.notice = ""
        if (state.side == FmSide.REMOTE) {
            if (refresh) remote?.refresh() else remote?.up()
            return
        }
        if (refresh) {
            openLocal(state.localDir)
        } else {
            val rootPath = fmCanonicalPath(state.localRoot)
            if (fmCanonicalPath(state.localDir) == rootPath) return
            val parent = state.localDir.parentFile ?: return
            val parentPath = fmCanonicalPath(parent)
            if (parentPath == rootPath || parentPath.startsWith(rootPath + File.separator)) openLocal(parent)
        }
    }

    private fun renderAll() {
        chrome.setSide(state.side)
        if (searchInput.text.toString() != state.query) searchInput.setText(state.query)
        listPanel.render()
        renderChrome()
        actionPanel.render()
        transferPanel.render(transferBox, latestTransferSnapshot)
    }

    private fun renderChrome() {
        val canUp = !state.busy && if (state.side == FmSide.LOCAL) {
            fmCanonicalPath(state.localDir) != fmCanonicalPath(state.localRoot) && state.localDir.parentFile != null
        } else {
            state.remote.available && state.remote.path != "."
        }
        val canRefresh = !state.busy && (state.side == FmSide.LOCAL || (state.remote.available && !state.remote.loading))
        chrome.setPath(
            when {
                state.side == FmSide.LOCAL -> state.currentPath
                !state.remote.available -> state.remote.reason
                state.remote.root.isEmpty() -> state.remote.path
                state.remote.path == "." -> state.remote.root
                else -> state.remote.root.trimEnd('/', '\\') + "/" + state.remote.path
            },
            canUp = canUp,
            canRefresh = canRefresh,
        )
        chrome.setJob(state.job)
    }

    private fun cancelCurrentJob() {
        if (state.remoteBusy) {
            state.cancelled = true
            state.notice = "当前远端操作完成后，将停止后续项目"
            actionPanel.render()
            return
        }
        actions.cancel()
    }

    private inner class ActionPanel {
        fun render() {
            actionsBox.removeAllViews()
            val selected = state.selectedEntries
            val idle = !state.busy
            actionsBox.addView(
                fmText(
                    context,
                    ui,
                    if (selected.isEmpty()) "选择文件或文件夹后进行操作" else "已选择 ${selected.size} 项",
                    11f,
                    R.color.nyc_text_muted,
                ).apply { setPadding(ui.dp(2), 0, 0, ui.dp(6)) },
            )
            if (state.side == FmSide.LOCAL) {
                renderLocalActions(selected, idle)
            } else {
                renderRemoteActions(selected, idle)
            }
            if (state.notice.isNotEmpty()) {
                actionsBox.addView(fmHint(context, ui, state.notice).apply {
                    setTextColor(ui.color(R.color.nyc_primary))
                    setPadding(ui.dp(2), ui.dp(5), ui.dp(2), 0)
                })
            }
        }

        private fun renderLocalActions(selected: List<FsEntry>, idle: Boolean) {
            val canOperate = idle && state.localErrorText.isEmpty()
            val first = fmActionRow(context, ui)
            first.addView(fmAction(context, ui, FmActionSpec("复制到…", canOperate && selected.isNotEmpty())) {
                dialogs.pickDirectory(state.localDir, store, state.localRoot) { actions.copySelection(it) }
            })
            first.addView(fmAction(context, ui, FmActionSpec("移动到…", canOperate && selected.isNotEmpty())) {
                dialogs.pickDirectory(state.localDir, store, state.localRoot) { actions.moveSelection(it) }
            })
            first.addView(
                fmAction(context, ui, FmActionSpec("删除", canOperate && selected.isNotEmpty(), FmButtonTone.DANGER)) {
                    dialogs.confirmDelete(selected.size, selected.count { it.isDir }) {
                        actions.deleteSelection()
                    }
                },
            )

            val second = fmActionRow(context, ui)
            second.addView(fmAction(context, ui, FmActionSpec("新建文件夹", canOperate)) {
                dialogs.promptNewFolder { name ->
                    val error = runCatching { store.makeDirectory(state.localDir, name) }.exceptionOrNull()
                    if (error == null) {
                        state.notice = "文件夹已创建"
                        openLocal(state.localDir)
                    } else {
                        Toast.makeText(context, fmDescribeError(error), Toast.LENGTH_SHORT).show()
                    }
                }
            })
            second.addView(fmAction(context, ui, FmActionSpec("重命名", canOperate && selected.size == 1)) {
                val item = selected.single()
                dialogs.promptRename(item.name) { name ->
                    val error = runCatching {
                        store.rename(File(state.localDir, item.name), name)
                    }.exceptionOrNull()
                    if (error == null) {
                        state.notice = "已重命名为 $name"
                        openLocal(state.localDir)
                    } else {
                        Toast.makeText(context, fmDescribeError(error), Toast.LENGTH_SHORT).show()
                    }
                }
            })
            actionsBox.addView(first)
            actionsBox.addView(second)
        }

        private fun renderRemoteActions(selected: List<FsEntry>, idle: Boolean) {
            val available = state.remote.available && remote != null
            val canWrite = available && remote?.opsAvailable == true && idle
            val canTransfer = available && idle && latestTransferSnapshot.activeCount == 0
            actionsBox.addView(renderRemoteTransfers(selected, canTransfer, available))
            actionsBox.addView(renderRemoteMutations(selected, canWrite))
            actionsBox.addView(renderRemoteDelete(selected, canWrite))
            if (!available) {
                actionsBox.addView(
                    fmHint(context, ui, state.remote.reason.ifEmpty { "先连接被控端，再浏览电脑文件" }),
                )
            } else if (latestTransferSnapshot.activeCount > 0) {
                actionsBox.addView(fmHint(context, ui, "已有文件传输正在进行，完成后再启动下一项传输。"))
            } else if (!canWrite) {
                actionsBox.addView(
                    fmHint(context, ui, remote?.opsReason ?: "当前远端操作暂不可用"),
                )
            }
            actionsBox.addView(
                fmHint(context, ui, "提示：电脑端内部复制与跨设备批量复制暂未开放；上传/下载目前按单个文件传输。"),
            )
        }

        private fun renderRemoteTransfers(
            selected: List<FsEntry>,
            canTransfer: Boolean,
            available: Boolean,
        ): LinearLayout {
            val row = fmActionRow(context, ui)
            row.addView(fmAction(context, ui, FmActionSpec("上传到此处", canTransfer, FmButtonTone.PRIMARY)) {
                remote?.pickUpload(state.remote.path)
            })
            val singleFile = selected.singleOrNull()?.takeIf { !it.isDir }
            row.addView(
                fmAction(
                    context,
                    ui,
                    FmActionSpec("下载到手机", canTransfer && singleFile != null, FmButtonTone.PRIMARY),
                ) {
                    val item = singleFile ?: return@fmAction
                    val path = com.nycdesk.app.protocol.FileBrowseMsg.childPath(state.remote.path, item.name)
                    if (remote?.download(path) != true) {
                        Toast.makeText(context, "已有文件传输正在进行，或下载请求未发送", Toast.LENGTH_SHORT).show()
                    } else {
                        state.notice = "已请求下载：${item.name}"
                        render()
                    }
                },
            )
            return row
        }

        private fun renderRemoteMutations(selected: List<FsEntry>, canWrite: Boolean): LinearLayout {
            val row = fmActionRow(context, ui)
            row.addView(fmAction(context, ui, FmActionSpec("新建文件夹", canWrite)) {
                dialogs.promptNewFolder { name ->
                    val path = com.nycdesk.app.protocol.FileBrowseMsg.childPath(state.remote.path, name.trim())
                    remote?.mutate(FmRemoteMutation.MakeDirectory(path)) { error ->
                        state.notice = error ?: "远端文件夹已创建"
                        if (error != null) {
                            Toast.makeText(context, error, Toast.LENGTH_SHORT).show()
                        } else {
                            remote?.refresh()
                        }
                        renderAll()
                    }
                }
            })
            row.addView(
                fmAction(context, ui, FmActionSpec("移动到…", canWrite && selected.isNotEmpty())) {
                    dialogs.promptRemoteTarget(state.remote.path) { target ->
                        runRemoteBatch(FmKind.MOVE, selected) { entry, path, callback ->
                            val destination = com.nycdesk.app.protocol.FileBrowseMsg.childPath(target, entry.name)
                            remote?.mutate(FmRemoteMutation.Move(path, destination), callback)
                                ?: callback("远端操作通道不可用")
                        }
                    }
                },
            )
            row.addView(
                fmAction(context, ui, FmActionSpec("重命名", canWrite && selected.size == 1)) {
                    val item = selected.single()
                    dialogs.promptRename(item.name) { name ->
                        val path = com.nycdesk.app.protocol.FileBrowseMsg.childPath(state.remote.path, item.name)
                        remote?.mutate(FmRemoteMutation.Rename(path, name.trim())) { error ->
                            state.notice = error ?: "已重命名为 $name"
                            if (error != null) {
                                Toast.makeText(context, error, Toast.LENGTH_SHORT).show()
                            } else {
                                remote?.refresh()
                            }
                            renderAll()
                        }
                    }
                },
            )
            return row
        }

        private fun renderRemoteDelete(selected: List<FsEntry>, canWrite: Boolean): LinearLayout {
            val row = fmActionRow(context, ui)
            row.addView(
                fmAction(
                    context,
                    ui,
                    FmActionSpec("永久删除", canWrite && selected.isNotEmpty(), FmButtonTone.DANGER),
                ) {
                    dialogs.confirmDelete(selected.size, selected.count { it.isDir }) {
                        runRemoteBatch(FmKind.DELETE, selected) { entry, path, callback ->
                            remote?.mutate(FmRemoteMutation.Delete(path, entry.isDir), callback)
                                ?: callback("远端操作通道不可用")
                        }
                    }
                },
            )
            return row
        }

        private fun runRemoteBatch(
            kind: FmKind,
            items: List<FsEntry>,
            operation: (FsEntry, String, (String?) -> Unit) -> Unit,
        ) {
            if (items.isEmpty() || state.remoteBusy) return
            val generation = remoteGeneration
            state.cancelled = false
            state.remoteBusy = true
            state.notice = ""
            state.job = FmJob(kind, items.size)
            renderAll()
            val failures = mutableListOf<FmFailure>()
            var succeeded = 0
            var index = 0
            lateinit var next: () -> Unit
            next = {
                if (state.cancelled || index >= items.size) {
                    state.remoteBusy = false
                    val summary = FmSummary(
                        kind,
                        items.size,
                        succeeded,
                        failures = failures,
                        cancelled = state.cancelled,
                    )
                    state.job = FmJob(kind, items.size, succeeded, summary = summary)
                    state.notice = summary.label()
                    if (succeeded > 0) state.remoteSelection = state.remoteSelection.cleared()
                    remote?.refresh()
                    renderAll()
                } else {
                    val item = items[index]
                    state.job = FmJob(kind, items.size, index, item.name)
                    renderChrome()
                    index++
                    operation(
                        item,
                        com.nycdesk.app.protocol.FileBrowseMsg.childPath(state.remote.path, item.name),
                    ) { error ->
                        main.post {
                            if (generation != remoteGeneration) return@post
                            if (error == null) {
                                succeeded++
                            } else {
                                failures.add(FmFailure(item.name, error))
                            }
                            next()
                        }
                    }
                }
            }
            next()
        }
    }

    private inner class ListPanel {
        fun render() {
            rows.renderHeader(
                headerBox,
                state,
                onSort = { key ->
                    state.sort = state.sort.toggled(key)
                    render()
                },
                onToggleAll = {
                    if (state.busy) return@renderHeader
                    val visible = state.visibleNames
                    val next = state.selection.names.toMutableSet()
                    val allSelected = visible.isNotEmpty() && visible.all { it in next }
                    if (allSelected) {
                        next.removeAll(visible.toSet())
                    } else {
                        next.addAll(visible)
                    }
                    val anchor = if (next.isEmpty()) {
                        null
                    } else {
                        state.selection.anchor?.takeIf { it in next } ?: next.first()
                    }
                    state.selection = FmSelection(next, anchor)
                    render()
                    actionPanel.render()
                },
            )
            rows.renderList(
                listBox,
                state,
                onRowTap = ::onRowTap,
                onToggle = ::onToggle,
                onLoadMore = { if (!state.busy) remote?.loadMore() },
            )
            val total = state.allEntries.size
            val visible = state.visibleEntries.size
            searchCount.text = if (state.query.isBlank()) {
                "${state.selection.count} 项已选"
            } else {
                "$visible/$total 项"
            }
        }

        private fun onRowTap(entry: FsEntry) {
            if (state.busy) return
            if (entry.isDir) {
                if (state.side == FmSide.LOCAL) {
                    openLocal(File(state.localDir, entry.name))
                } else {
                    remote?.enter(entry.name)
                }
            } else {
                onToggle(entry)
            }
        }

        private fun onToggle(entry: FsEntry) {
            if (state.busy) return
            state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
            render()
            actionPanel.render()
        }
    }

}
