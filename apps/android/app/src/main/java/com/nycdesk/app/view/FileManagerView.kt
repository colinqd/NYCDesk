package com.nycdesk.app.view

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import com.nycdesk.app.R
import java.io.File
import java.util.concurrent.Executor
import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.files.FmRemoteSnapshot
import com.nycdesk.app.files.FmRemoteSource
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.FmSide
import com.nycdesk.app.files.FmSelection
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.files.fmRealPath
import com.nycdesk.app.files.fmRefreshRootReadability
import com.nycdesk.app.files.fmUpWithin
import com.nycdesk.app.files.startRootList
import com.nycdesk.app.files.FmRemoteMutation
import com.nycdesk.app.files.FmRemoteBatchRunner
import com.nycdesk.app.files.FmKind
import com.nycdesk.app.files.FmSafOps
import com.nycdesk.app.files.fmChromePath
import com.nycdesk.app.files.fmOpenLocal
import com.nycdesk.app.files.fmEnterSafRoot
import com.nycdesk.app.files.fmSafEnter
import com.nycdesk.app.files.fmOpenSaf
import com.nycdesk.app.files.fmSafUp
import com.nycdesk.app.files.fmLocalMkdir
import com.nycdesk.app.files.fmLocalRename
import com.nycdesk.app.files.fmLocalReload

// FmRemoteSnapshot/FmRemoteSource 统一用 files/ 的版本（合并去重，本包不留复制）。



/**
 * 文件管理全屏页（手机没有「独立窗口」这个概念，所以是盖住控制页的一整页）。
 *
 * 与桌面端的两栏不同：手机竖屏放不下两栏，用顶部分段切换「本机 / 被控端」，一次只显示一侧。
 * **语义不变**：目录在前、可排序、多选、批量动作、进度与冲突。
 *
 * 这一层只做「接线 + 导航」：外壳条在 [FmChrome]、列表在 [FmListRenderer]、
 * 对话框在 [FmDialogs]、批量动作在 [FmActions]、状态在 [FmPageState]。
 * 本机侧从**存储位置表**开始（[FmRoot]）：能读的位置点进去，读不到的当场说明
 * 要「所有文件访问」授权并送系统设置；被控端侧只有浏览可用 —— 远端写操作要协议，
 * 没接入时按钮是灰的 + 一句原因，不是「按下去弹异常」。
 */
@Suppress("LongParameterList") // View 的构造就是 DI 接线：八个依赖各有职责，收进参数对象只会把同一张清单换个地方放。
class FileManagerView(
    context: Context,
    private val ui: Ui,
    private val store: LocalFileStore,
    roots: List<FmRoot>,
    private val remote: FmRemoteSource? = null,
    private val onStorageAccess: () -> Unit = {},
    /** 「传输」区（两行通道/剪贴板状态、粘贴远端剪贴板、传输行、要约）：由 FilePaneController 建。 */
    private val transferView: View? = null,
    /** 「发送文件」：手机 → 电脑。null = 这一层拿不到传输通道（测试/无会话），不画入口。 */
    private val onSendFile: (() -> Unit)? = null,
    private val onClose: () -> Unit,
    /** SAF 授权目录的读写后端；null = 没有（测试/旧路径，只影响授权目录）。 */
    private val saf: FmSafOps? = null,
    /** 「授权目录」按钮：打开系统 SAF 目录选择器。 */
    private val onAddSafTree: () -> Unit = {},
) : LinearLayout(context) {

    private val state = FmPageState(
        roots.firstOrNull { it.readable }?.dir
            ?: roots.lastOrNull()?.dir
            ?: File("/"),
    )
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
        onLocalReload = {
            fmLocalReload(state, store, saf)
            renderAll()
        },
    )
    init { state.safOps = saf }

    /** 远端批量的代数：新一批开始时递增，旧批的迟到回调用它识别自己已过期。 */
    private var remoteBatchSeq = 0L

    private val remoteBatch = FmRemoteBatchRunner(
        state = state,
        childPath = { dir, name -> remote?.pathFor(dir, name) ?: name },
        mainExecutor = Executor { runnable -> main.post(runnable) },
        generation = { remoteBatchSeq },
        onStateChanged = { renderChrome() },
        refreshRemote = { remote?.refresh() },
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
        state.roots = roots
        setBackgroundColor(ui.color(R.color.nyc_bg))
        chrome.onClose = { onClose() }
        chrome.onPickSide = { next ->
            // 本机/被控端切换；远端首切才启动浏览。收在 lambda 里不是省行数：这条
            // 切换语义只有这一页用，挂去 FmPageController 反而多一层间接。
            if (state.side != next) {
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
        }
        chrome.onUp = { navigate(refresh = false) }
        chrome.onHome = { state.startRootList(); renderAll() }
        chrome.onRefresh = { navigate(refresh = true) }
        chrome.onCancelJob = { actions.cancel() }
        chrome.onSendFile = { onSendFile?.invoke() }
        chrome.onAddSafTree = { onAddSafTree() }
        addView(chrome.titleBar(), LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_touch)))
        // 「传输」区在标题栏下、目录列表上方（NYCD-494：原画面页文件浮层并入这一页）。
        transferView?.let {
            addView(it, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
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
        state.startRootList()
        renderAll()
    }

    /** 会话读线程推上来的远端快照（Activity 已切回主线程）。 */
    fun onRemoteSnapshot(snapshot: FmRemoteSnapshot) {
        state.remote = snapshot
        if (state.side == FmSide.REMOTE) {
            renderAll()
        }
    }

    /** 点了一个存储位置：SAF 授权目录走 document 树；普通目录现场读，读不到送系统授权页并提示。 */
    private fun enterRoot(root: FmRoot) {
        if (root.treeUri.isNotEmpty()) {
            val ops = saf ?: return
            fmEnterSafRoot(state, ops, root)
            renderAll()
            return
        }
        if (!root.readable) {
            onStorageAccess()
            fmToast(context, "没有权限读取「${root.label}」：请到系统设置开启「所有文件访问」授权")
            return
        }
        state.localRoot = root.dir
        state.atRootList = false
        openLocal(root.dir)
    }

    /** 存储授权回来后重算位置表（读不到的那几条会变成可进入）；只有根列表页需要重画。 */
    fun setRoots(roots: List<FmRoot>, revealRoots: Boolean = false) {
        state.roots = roots
        if (revealRoots) {
            state.side = FmSide.LOCAL
            state.startRootList()
        }
        if (state.atRootList) renderAll()
    }

    private fun openLocal(dir: File) {
        fmOpenLocal(state, store, dir)
        renderAll()
    }

    /** 上一级 / 刷新共用一条导航（两者只差「去哪」这一件事，拆两个函数只是多一份分支）。 */
    private fun navigate(refresh: Boolean) {
        if (state.side == FmSide.REMOTE) {
            if (refresh) remote?.refresh() else remote?.up()
            return
        }
        if (state.inSaf) {
            val ops = saf ?: return
            if (refresh) fmOpenSaf(state, ops, state.localSafDocId) else fmSafUp(state, ops)
            renderAll()
            return
        }
        if (state.atRootList) {
            // 位置表上没有更上层；刷新 = 现场重新探测各位置的可读性（授权可能刚被给了/收回了）。
            if (refresh) {
                state.roots = fmRefreshRootReadability(state.roots)
                renderAll()
            }
            return
        }
        if (refresh) {
            openLocal(state.localDir)
            return
        }
        if (fmRealPath(state.localDir) == fmRealPath(state.localRoot)) {
            // 到根了：「上一级」回存储位置表，绝不走进 Android/data 这类不允许列举的父目录。
            state.startRootList()
            renderAll()
            return
        }
        val parent = fmUpWithin(state.localRoot, state.localDir) ?: return
        openLocal(parent)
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
        if (state.side == FmSide.LOCAL && state.atRootList) {
            rows.renderRoots(listBox, state.roots, onPick = { enterRoot(it) })
        } else {
            rows.renderList(
                listBox,
                state,
                onRowTap = { onRowTap(it) },
                onToggle = { entry ->
                    state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
                    renderAll()
                },
            )
        }
        renderChrome()
        renderActions()
    }

    private fun renderChrome() {
        chrome.setPath(fmChromePath(state))
        chrome.setJob(state.job)
    }

    private fun renderActions() {
        actionsBox.removeAllViews()
        val selected = state.selectedEntries
        val local = state.side == FmSide.LOCAL && !state.busy && !state.atRootList
        val row1 = LinearLayout(context).apply { orientation = HORIZONTAL }
        row1.addView(
            fmActionButton(context, ui, "复制到…", local && !state.inSaf && selected.isNotEmpty()) {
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
                    val error = fmLocalMkdir(state, store, saf, name)
                    if (error == null) fmLocalReload(state, store, saf) else fmToast(context, error)
                    renderAll()
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        row2.addView(
            fmActionButton(context, ui, "重命名", local && selected.size == 1) {
                val item = selected.single()
                dialogs.promptRename(item.name) { name ->
                    val error = fmLocalRename(state, store, saf, item, name)
                    if (error == null) fmLocalReload(state, store, saf) else fmToast(context, error)
                    renderAll()
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        actionsBox.addView(row1)
        actionsBox.addView(row2)
        if (state.side == FmSide.REMOTE) renderRemoteActions(selected, row1, row2)
        if (state.inSaf) actionsBox.addView(fmHint(context, ui, "SAF 授权目录支持新建/重命名/删除；跨位置复制请用「发送文件」"))
    }

    /** 被控端那一侧的动作条：能力层接上了就是真按钮，没接上给一句能照着做的原因。 */
    private fun renderRemoteActions(selected: List<FsEntry>, row1: LinearLayout, row2: LinearLayout) {
        val opsReady = remote?.opsAvailable == true && !state.busy
        row1.addView(
            fmActionButton(context, ui, "删除远端", opsReady && selected.isNotEmpty()) {
                dialogs.confirmDelete(
                    selected.size,
                    selected.count { it.isDir },
                ) {
                    remoteBatchSeq += 1
                    remoteBatch.run(FmKind.DELETE, selected) { entry, path, cb ->
                        remote?.mutate(FmRemoteMutation.Delete(path, entry.isDir), cb)
                    }
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        row2.addView(
            fmActionButton(context, ui, "新建文件夹", opsReady) {
                dialogs.promptNewFolder { name ->
                    remote?.mutate(FmRemoteMutation.MakeDirectory(remote.pathFor(state.remote.path, name))) { error ->
                        if (error == null) remote?.refresh() else fmToast(context, error)
                    }
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        row2.addView(
            fmActionButton(context, ui, "重命名", opsReady && selected.size == 1) {
                val item = selected.single()
                dialogs.promptRename(item.name) { name ->
                    remote?.mutate(FmRemoteMutation.Rename(remote.pathFor(state.remote.path, item.name), name)) { error ->
                        if (error == null) remote?.refresh() else fmToast(context, error)
                    }
                }
            },
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        actionsBox.addView(fmHint(context, ui, "移动到对侧 / 跨机复制要走传输通道：${remote?.opsReason ?: "被控端写操作还没有接入"}"))
    }

    private fun onRowTap(entry: FsEntry) {
        if (!entry.isDir) {
            state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
            renderAll()
            return
        }
        when {
            state.side == FmSide.REMOTE -> remote?.enter(entry.name)
            state.inSaf -> saf?.let { fmSafEnter(state, it, entry); renderAll() }
            else -> openLocal(File(state.localDir, entry.name))
        }
    }
}