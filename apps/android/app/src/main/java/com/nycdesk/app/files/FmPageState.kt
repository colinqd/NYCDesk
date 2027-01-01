package com.nycdesk.app.files

import java.io.File

/**
 * 文件管理页共享状态。两侧各自保留目录排序与选择；切换本机/被控端不会丢掉用户正在处理的选区。
 */
class FmPageState(
    /** 本机侧当前激活的根：进入「存储位置」表里的某个位置时会被重新锚定（上一级以此为准）。 */
    var localRoot: File,
) {
    var side: FmSide = FmSide.LOCAL
    var localDir: File = localRoot

    /**
     * 本机侧的「存储位置」页（根列表，见 [LocalRoots.kt] 的现场说明）：
     * 此时列表画的是位置表而不是某个目录的子项，进入某个根后本位为 false。
     */
    var atRootList: Boolean = true

    /** 位置表本身（可进入的根 + 读不到的根及其授权提示），由界面层现场探测后送进来。 */
    var roots: List<FmRoot> = emptyList()
    var localEntries: List<FsEntry> = emptyList()

    /** 本机目录读不出来时的原因（权限/已删除）；空 = 正常。绝不静默当成空目录。 */
    var localError: String = ""

    /** 非空 = 当前在本机 SAF 授权目录里浏览（tree URI / 当前 document id / 面包屑栈）。 */
    var localSafTree: String = ""
    var localSafLabel: String = ""
    var localSafDocId: String = ""
    var localSafTrail: MutableList<Pair<String, String>> = mutableListOf()

    val inSaf: Boolean get() = localSafTree.isNotEmpty()

    /** SAF 读写后端（由页面注入；null = 当前没有）。 */
    var safOps: FmSafOps? = null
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
        get() = when {
            side == FmSide.LOCAL && atRootList -> "存储位置"
            side == FmSide.LOCAL && inSaf -> fmSafCurrentPath(this)
            side == FmSide.LOCAL -> localDir.path
            else -> remote.path
        }

    val selectedEntries: List<FsEntry>
        get() = fmSort(allEntries, sort).filter { selection.contains(it.name) }

    val visibleNames: List<String>
        get() = visibleEntries.map { it.name }

    val busy: Boolean
        get() = remoteBusy || (job?.running ?: false)
}
