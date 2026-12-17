package com.nycdesk.app.files

import java.io.File

/**
 * 文件管理页共享状态。两侧各自保留目录排序与选择；切换本机/被控端不会丢掉用户正在处理的选区。
 */
class FmPageState(val localRoot: File) {
    var side: FmSide = FmSide.LOCAL
    var localDir: File = localRoot
    var localEntries: List<FsEntry> = emptyList()
    var localErrorText: String = ""
    var remote: FmRemoteSnapshot = FmRemoteSnapshot()
    var localSort: FmSort = FmSort()
    var remoteSort: FmSort = FmSort()
    var localSelection: FmSelection = FmSelection()
    var remoteSelection: FmSelection = FmSelection()
    var localQuery: String = ""
    var remoteQuery: String = ""
    var query: String
        get() = if (side == FmSide.LOCAL) localQuery else remoteQuery
        set(value) {
            if (side == FmSide.LOCAL) localQuery = value else remoteQuery = value
        }
    var job: FmJob? = null
    @Volatile var cancelled: Boolean = false
    var applyAll: FmConflict? = null
    var remoteStarted: Boolean = false
    var remoteBusy: Boolean = false
    var notice: String = ""

    var sort: FmSort
        get() = if (side == FmSide.LOCAL) localSort else remoteSort
        set(value) {
            if (side == FmSide.LOCAL) localSort = value else remoteSort = value
        }

    var selection: FmSelection
        get() = if (side == FmSide.LOCAL) localSelection else remoteSelection
        set(value) {
            if (side == FmSide.LOCAL) localSelection = value else remoteSelection = value
        }

    val allEntries: List<FsEntry>
        get() = if (side == FmSide.LOCAL) localEntries else remote.entries

    /** 过滤只影响当前列表；用户切换搜索词时，已选项不会意外丢失。 */
    val visibleEntries: List<FsEntry>
        get() = fmSort(allEntries, sort).filter {
            query.isBlank() || it.name.contains(query.trim(), ignoreCase = true)
        }

    val currentPath: String
        get() = if (side == FmSide.LOCAL) localDir.path else remote.path

    val selectedEntries: List<FsEntry>
        get() = fmSort(allEntries, sort).filter { selection.contains(it.name) }

    val visibleNames: List<String>
        get() = visibleEntries.map { it.name }

    val busy: Boolean
        get() = remoteBusy || (job?.running ?: false)
}
