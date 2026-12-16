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
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import java.io.File

/** 被控端目录快照。 */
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

    fun makeDirectory(path: String, callback: (String?) -> Unit) = callback(opsReason)
    fun delete(path: String, recursive: Boolean, callback: (String?) -> Unit) = callback(opsReason)
    fun rename(path: String, name: String, callback: (String?) -> Unit) = callback(opsReason)
    fun move(from: String, to: String, callback: (String?) -> Unit) = callback(opsReason)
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
    private var transferSnapshot = FileTransferSnapshot()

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
        dialogs = dialogs,
        main = main,
        onStateChanged = { renderChrome(); renderActions() },
        onLocalReload = { openLocal(state.localDir) },
    )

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
                renderList()
            }
            override fun afterTextChanged(s: Editable?) = Unit
        })
        openLocal(state.localRoot)
    }

    /** 会话侧推送远端目录快照；包括分页和迟到应答处理后的完整列表。 */
    fun onRemoteSnapshot(snapshot: FmRemoteSnapshot) {
        state.remote = snapshot
        state.remoteSelection = state.remoteSelection.retained(snapshot.entries.map { it.name })
        if (!snapshot.available) {
            state.remoteStarted = false
            state.cancelled = true
        } else if (state.side == FmSide.REMOTE && !state.remoteStarted) {
            state.remoteStarted = true
            remote?.start()
        }
        if (state.side == FmSide.REMOTE) renderAll()
    }

    /** 会话断开时清理远端执行态；本机目录、搜索与选择仍保留。 */
    fun onSessionEnded() {
        state.cancelled = true
        state.remoteBusy = false
        state.remoteStarted = false
        state.job = null
        state.remote = FmRemoteSnapshot(
            available = false,
            reason = "会话已结束：重新连接电脑后可继续管理远端文件",
        )
        state.remoteSelection = FmSelection()
        if (state.side == FmSide.REMOTE) renderAll()
    }

    /** 上传/下载控制器的进度状态。 */
    fun onTransferSnapshot(snapshot: FileTransferSnapshot) {
        transferSnapshot = snapshot
        renderTransfers()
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
        val targetPath = canonical(directory)
        val rootPath = canonical(state.localRoot)
        if (targetPath != rootPath && !targetPath.startsWith(rootPath + File.separator)) {
            state.notice = "出于安全限制，不能离开 NYCDesk 可访问的本机目录"
            renderAll()
            return
        }
        state.localDir = directory
        val result = runCatching { store.list(directory) }
        state.localEntries = result.getOrElse { emptyList() }
        state.localSelection = state.localSelection.retained(state.localEntries.map { it.name })
        if (result.isFailure) state.notice = fmDescribeError(result.exceptionOrNull()!!)
        renderAll()
    }

    private fun navigate(refresh: Boolean) {
        state.notice = ""
        if (state.side == FmSide.REMOTE) {
            if (refresh) remote?.refresh() else remote?.up()
            return
        }
        if (refresh) {
            openLocal(state.localDir)
        } else {
            val rootPath = canonical(state.localRoot)
            if (canonical(state.localDir) == rootPath) return
            val parent = state.localDir.parentFile ?: return
            val parentPath = canonical(parent)
            if (parentPath == rootPath || parentPath.startsWith(rootPath + File.separator)) openLocal(parent)
        }
    }

    private fun renderAll() {
        chrome.setSide(state.side)
        if (searchInput.text.toString() != state.query) searchInput.setText(state.query)
        renderList()
        renderChrome()
        renderActions()
        renderTransfers()
    }

    private fun renderList() {
        rows.renderHeader(
            headerBox,
            state,
            onSort = { key ->
                state.sort = state.sort.toggled(key)
                renderList()
            },
            onToggleAll = {
                val visible = state.visibleNames
                val next = state.selection.names.toMutableSet()
                val allVisibleSelected = visible.isNotEmpty() && visible.all { it in next }
                if (allVisibleSelected) next.removeAll(visible.toSet()) else next.addAll(visible)
                val anchor = if (next.isEmpty()) null else {
                    state.selection.anchor?.takeIf { it in next } ?: next.first()
                }
                state.selection = FmSelection(next, anchor)
                renderList()
                renderActions()
            },
        )
        rows.renderList(
            listBox,
            state,
            onRowTap = { onRowTap(it) },
            onToggle = { onToggle(it) },
            onLoadMore = { remote?.loadMore() },
        )
        val total = state.allEntries.size
        val visible = state.visibleEntries.size
        searchCount.text = if (state.query.isBlank()) "${state.selection.count} 项已选" else "$visible/$total 项"
    }

    private fun renderChrome() {
        val canUp = if (state.side == FmSide.LOCAL) {
            canonical(state.localDir) != canonical(state.localRoot) && state.localDir.parentFile != null
        } else {
            state.remote.available && state.remote.path != "."
        }
        val canRefresh = state.side == FmSide.LOCAL || (state.remote.available && !state.remote.loading)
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

    private fun renderActions() {
        actionsBox.removeAllViews()
        val selected = state.selectedEntries
        val idle = !state.busy
        val selectedLabel = fmText(
            context, ui,
            if (selected.isEmpty()) "选择文件或文件夹后进行操作" else "已选择 ${selected.size} 项",
            11f, R.color.nyc_text_muted,
        ).apply { setPadding(ui.dp(2), 0, 0, ui.dp(6)) }
        actionsBox.addView(selectedLabel)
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
        val rowOne = actionRow()
        rowOne.addView(action("复制到…", idle && selected.isNotEmpty()) {
            dialogs.pickDirectory(state.localDir, store, state.localRoot) { actions.copySelection(it) }
        }, weighted())
        rowOne.addView(action("移动到…", idle && selected.isNotEmpty()) {
            dialogs.pickDirectory(state.localDir, store, state.localRoot) { actions.moveSelection(it) }
        }, weighted())
        rowOne.addView(action("删除", idle && selected.isNotEmpty(), FmButtonTone.DANGER) {
            dialogs.confirmDelete(selected.size, selected.count { it.isDir }) { actions.deleteSelection() }
        }, weighted())

        val rowTwo = actionRow()
        rowTwo.addView(action("新建文件夹", idle) {
            dialogs.promptNewFolder { name ->
                val error = runCatching { store.makeDirectory(state.localDir, name) }.exceptionOrNull()
                if (error == null) {
                    state.notice = "文件夹已创建"
                    openLocal(state.localDir)
                } else {
                    toast(fmDescribeError(error))
                }
            }
        }, weighted())
        rowTwo.addView(action("重命名", idle && selected.size == 1) {
            val item = selected.single()
            dialogs.promptRename(item.name) { name ->
                val error = runCatching {
                    store.rename(File(state.localDir, item.name), name)
                }.exceptionOrNull()
                if (error == null) {
                    state.notice = "已重命名为 $name"
                    openLocal(state.localDir)
                } else {
                    toast(fmDescribeError(error))
                }
            }
        }, weighted())
        actionsBox.addView(rowOne)
        actionsBox.addView(rowTwo)
    }

    private fun renderRemoteActions(selected: List<FsEntry>, idle: Boolean) {
        val available = state.remote.available && remote != null
        val canWrite = available && remote?.opsAvailable == true && idle
        val rowOne = actionRow()
        rowOne.addView(action("上传到此处", available && idle, FmButtonTone.PRIMARY) {
            remote?.pickUpload(state.remote.path)
        }, weighted())
        val singleFile = selected.singleOrNull()?.takeIf { !it.isDir }
        rowOne.addView(action("下载到手机", available && idle && singleFile != null, FmButtonTone.PRIMARY) {
            val item = singleFile ?: return@action
            val path = remoteChildPath(state.remote.path, item.name)
            if (remote?.download(path) != true) toast("已有文件传输正在进行，或下载请求未发送")
            else {
                state.notice = "已请求下载：${item.name}"
                renderActions()
            }
        }, weighted())
        val rowTwo = actionRow()
        rowTwo.addView(action("新建文件夹", canWrite) {
            dialogs.promptNewFolder { name ->
                val path = remoteChildPath(state.remote.path, name.trim())
                remote?.makeDirectory(path) { error ->
                    state.notice = error ?: "远端文件夹已创建"
                    if (error != null) {
                        toast(error)
                    } else {
                        remote?.refresh()
                    }
                    renderAll()
                }
            }
        }, weighted())
        rowTwo.addView(action("移动到…", canWrite && selected.isNotEmpty()) {
            dialogs.promptRemoteTarget(state.remote.path) { target ->
                runRemoteBatch(FmKind.MOVE, selected) { entry, path, callback ->
                    remote?.move(path, remoteChildPath(target, entry.name), callback)
                        ?: callback("远端操作通道不可用")
                }
            }
        }, weighted())
        rowTwo.addView(action("重命名", canWrite && selected.size == 1) {
            val item = selected.single()
            dialogs.promptRename(item.name) { name ->
                remote?.rename(remoteChildPath(state.remote.path, item.name), name.trim()) { error ->
                    state.notice = error ?: "已重命名为 $name"
                    if (error != null) toast(error) else remote?.refresh()
                    renderAll()
                }
            }
        }, weighted())
        val rowThree = actionRow()
        rowThree.addView(action("永久删除", canWrite && selected.isNotEmpty(), FmButtonTone.DANGER) {
            dialogs.confirmDelete(selected.size, selected.count { it.isDir }) {
                runRemoteBatch(FmKind.DELETE, selected) { entry, path, callback ->
                    remote?.delete(path, recursive = entry.isDir, callback = callback)
                        ?: callback("远端操作通道不可用")
                }
            }
        }, LayoutParams(0, ui.dp(42), 1f))
        actionsBox.addView(rowOne)
        actionsBox.addView(rowTwo)
        actionsBox.addView(rowThree)
        if (!available) {
            actionsBox.addView(fmHint(context, ui, state.remote.reason.ifEmpty { "先连接被控端，再浏览电脑文件" }))
        } else if (!canWrite) {
            actionsBox.addView(fmHint(context, ui, remote?.opsReason ?: "当前远端操作暂不可用"))
        }
        actionsBox.addView(fmHint(
            context,
            ui,
            "提示：电脑端内部复制与跨设备批量复制暂未开放；上传/下载目前按单个文件传输。",
        ))
    }

    private fun runRemoteBatch(
        kind: FmKind,
        items: List<FsEntry>,
        operation: (FsEntry, String, (String?) -> Unit) -> Unit,
    ) {
        if (items.isEmpty() || state.remoteBusy) return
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
                val summary = FmSummary(kind, items.size, succeeded, failures = failures, cancelled = state.cancelled)
                state.job = FmJob(kind, items.size, succeeded, summary = summary)
                state.notice = summary.label()
                if (succeeded > 0) state.remoteSelection = state.remoteSelection.cleared()
                remote?.refresh()
                renderAll()
            } else {
                val item = items[index]
                state.job = FmJob(kind, items.size, index, item.name)
                renderChrome()
                val current = index++
                operation(item, remoteChildPath(state.remote.path, item.name)) { error ->
                    main.post {
                        if (error == null) succeeded++ else failures.add(FmFailure(item.name, error))
                        if (!state.cancelled && current + 1 < items.size) {
                            next()
                        } else {
                            next()
                        }
                    }
                }
            }
        }
        next()
    }

    private fun renderTransfers() {
        transferBox.removeAllViews()
        val rows = transferSnapshot.rows
        val visible = rows.filter { it.active }.take(2) + rows.filterNot { it.active }.take(1)
        if (visible.isEmpty()) return
        transferBox.addView(fmText(context, ui, "文件传输", 11f, R.color.nyc_text_muted).apply {
            typeface = android.graphics.Typeface.DEFAULT_BOLD
            setPadding(0, ui.dp(4), 0, ui.dp(4))
        })
        visible.forEach { row -> transferBox.addView(transferRow(row)) }
    }

    private fun transferRow(row: TransferRow): View {
        val label = when (row.stage) {
            TransferStage.HASHING -> "正在校验文件"
            TransferStage.OFFERING -> "正在建立传输"
            TransferStage.SENDING -> if (row.inbound) "正在下载" else "正在上传"
            TransferStage.VERIFYING -> "正在校验完整性"
            TransferStage.DONE -> "传输完成"
            TransferStage.FAILED -> "传输失败"
            TransferStage.CANCELLED -> "已取消"
        }
        val box = LinearLayout(context).apply {
            orientation = VERTICAL
            setPadding(ui.dp(8), ui.dp(5), ui.dp(8), ui.dp(5))
            background = context.getDrawable(R.drawable.bg_card)
        }
        val top = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        top.addView(fmText(context, ui, row.name, 11f, R.color.nyc_text), LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        top.addView(fmText(context, ui, label, 10f, if (row.stage == TransferStage.FAILED) R.color.nyc_danger else R.color.nyc_text_muted))
        box.addView(top)
        if (row.totalBytes > 0L) {
            val percent = (row.sentBytes * 100 / row.totalBytes).coerceIn(0L, 100L)
            box.addView(fmHint(context, ui, "${fmFormatSize(row.sentBytes)} / ${fmFormatSize(row.totalBytes)} · $percent%"))
        }
        if (row.detail.isNotEmpty() && row.stage != TransferStage.SENDING) {
            box.addView(fmHint(context, ui, row.detail))
        }
        return box
    }

    private fun onRowTap(entry: FsEntry) {
        if (entry.isDir) {
            if (state.side == FmSide.LOCAL) openLocal(File(state.localDir, entry.name))
            else remote?.enter(entry.name)
            return
        }
        onToggle(entry)
    }

    private fun onToggle(entry: FsEntry) {
        state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
        renderList()
        renderActions()
    }

    private fun cancelCurrentJob() {
        if (state.remoteBusy) {
            state.cancelled = true
            state.notice = "当前远端操作完成后，将停止后续项目"
            renderActions()
            return
        }
        actions.cancel()
    }

    private fun action(
        label: String,
        enabled: Boolean,
        tone: FmButtonTone = FmButtonTone.SECONDARY,
        onClick: () -> Unit,
    ): TextView = fmActionButton(context, ui, label, enabled, tone, onClick).apply {
        layoutParams = LayoutParams(0, ui.dp(42), 1f).apply {
            marginStart = ui.dp(3)
            marginEnd = ui.dp(3)
        }
    }

    private fun actionRow(): LinearLayout = LinearLayout(context).apply {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setPadding(0, ui.dp(2), 0, ui.dp(2))
    }

    private fun weighted(): LayoutParams = LayoutParams(0, ui.dp(42), 1f).apply {
        marginStart = ui.dp(3)
        marginEnd = ui.dp(3)
    }

    private fun remoteChildPath(parent: String, name: String): String =
        com.nycdesk.app.protocol.FileBrowseMsg.childPath(parent, name)

    private fun canonical(file: File): String =
        runCatching { file.canonicalPath }.getOrElse { file.absolutePath }

    private fun toast(message: String) {
        Toast.makeText(context, message, Toast.LENGTH_SHORT).show()
    }
}
