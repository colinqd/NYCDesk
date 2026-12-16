package com.nycdesk.app.files

import java.io.File

/** 文件管理页的纯 Kotlin 状态协调器；不依赖 Android View、Handler 或 Toast。 */
class FmPageController(
    val state: FmPageState,
    private val store: LocalFileStore,
) {
    var remoteGeneration: Long = 0L
        private set

    /** 返回 true 表示当前页首次进入远端侧，需要 UI 启动远端目录请求。 */
    fun switchSide(next: FmSide): Boolean {
        if (state.side == next || state.busy) return false
        state.side = next
        state.notice = ""
        if (next != FmSide.REMOTE || state.remoteStarted) return false
        state.remoteStarted = true
        return true
    }

    fun isSwitchBlocked(next: FmSide): Boolean = state.side != next && state.busy

    /** 取消远端批次时只停止后续项目，不中断当前在途请求。 */
    fun cancelCurrentJob(): Boolean {
        if (!state.remoteBusy) return false
        state.cancelled = true
        state.notice = "当前远端操作完成后，将停止后续项目"
        return true
    }

    /** 应用远端快照；返回 true 表示应启动首次远端目录读取。 */
    fun onRemoteSnapshot(snapshot: FmRemoteSnapshot): Boolean {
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
            return false
        }
        if (state.side == FmSide.REMOTE && !state.remoteStarted) {
            state.remoteStarted = true
            return true
        }
        return false
    }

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
    }

    /** 本机路径必须始终位于用户授权的根目录内；结果包含可展示的错误信息。 */
    fun openLocal(directory: File): FmLocalOpenResult {
        val targetPath = fmCanonicalPath(directory)
        val rootPath = fmCanonicalPath(state.localRoot)
        if (targetPath != rootPath && !targetPath.startsWith(rootPath + File.separator)) {
            state.notice = "出于安全限制，不能离开 NYCDesk 可访问的本机目录"
            return FmLocalOpenResult.Blocked
        }
        if (fmCanonicalPath(state.localDir) != targetPath) state.localSelection = FmSelection()
        state.localDir = directory
        val result = runCatching { store.list(directory) }
        state.localEntries = result.getOrElse { emptyList() }
        state.localErrorText = result.exceptionOrNull()?.let(::fmDescribeError).orEmpty()
        state.localSelection = state.localSelection.retained(state.localEntries.map { it.name })
        if (state.localErrorText.isNotEmpty()) state.notice = ""
        return FmLocalOpenResult.Opened
    }

    /** 返回本机导航目标；远端导航仍由会话适配器执行。 */
    fun localNavigationTarget(refresh: Boolean): File? {
        if (state.busy) return null
        state.notice = ""
        if (refresh) return state.localDir
        val rootPath = fmCanonicalPath(state.localRoot)
        if (fmCanonicalPath(state.localDir) == rootPath) return null
        val parent = state.localDir.parentFile ?: return null
        val parentPath = fmCanonicalPath(parent)
        return parent.takeIf { parentPath == rootPath || parentPath.startsWith(rootPath + File.separator) }
    }

    fun toggleAllVisible() {
        if (state.busy) return
        val visible = state.visibleNames
        val next = state.selection.names.toMutableSet()
        val allSelected = visible.isNotEmpty() && visible.all { it in next }
        if (allSelected) next.removeAll(visible.toSet()) else next.addAll(visible)
        val anchor = if (next.isEmpty()) null else state.selection.anchor?.takeIf { it in next } ?: next.first()
        state.selection = FmSelection(next, anchor)
    }

    fun toggle(entry: FsEntry) {
        if (state.busy) return
        state.selection = state.selection.tap(entry.name, state.visibleNames, ctrl = true, shift = false)
    }

    fun canNavigateUp(): Boolean = !state.busy && if (state.side == FmSide.LOCAL) {
        fmCanonicalPath(state.localDir) != fmCanonicalPath(state.localRoot) && state.localDir.parentFile != null
    } else {
        state.remote.available && state.remote.path != "."
    }

    fun canRefresh(): Boolean = !state.busy &&
        (state.side == FmSide.LOCAL || (state.remote.available && !state.remote.loading))

    fun displayPath(): String = when {
        state.side == FmSide.LOCAL -> state.currentPath
        !state.remote.available -> state.remote.reason
        state.remote.root.isEmpty() -> state.remote.path
        state.remote.path == "." -> state.remote.root
        else -> state.remote.root.trimEnd('/', '\\') + "/" + state.remote.path
    }
}

sealed class FmLocalOpenResult {
    data object Opened : FmLocalOpenResult()
    data object Blocked : FmLocalOpenResult()
}
