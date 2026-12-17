package com.nycdesk.app.view

import java.io.File

/**
 * 文件管理页的共享状态（一个可变对象，页面/列表/动作三处都读它）。
 *
 * 抽出来不是为了「架构好看」：手机上这一页的 UI 是三块（外壳条、列表、动作条），
 * 三块都读同一份「当前在哪一侧 / 选了谁 / 正在跑什么」。把状态挂在这个对象上，
 * 三块各自都能独立成类，detekt 的「一个类里的函数数」上限也就不会因为挤在一起而爆。
 */
class FmPageState(val localRoot: File) {
    var side: FmSide = FmSide.LOCAL
    var localDir: File = localRoot
    var localEntries: List<FsEntry> = emptyList()
    var remote: FmRemoteSnapshot = FmRemoteSnapshot()
    var sort: FmSort = FmSort()
    var selection: FmSelection = FmSelection()
    var job: FmJob? = null
    var cancelled: Boolean = false
    var applyAll: FmConflict? = null
    var remoteStarted: Boolean = false

    /** 当前一侧排序后的可见条目（列表与批量动作都读它，顺序一致）。 */
    val visibleEntries: List<FsEntry>
        get() = fmSort(if (side == FmSide.LOCAL) localEntries else remote.entries, sort)

    val currentPath: String
        get() = if (side == FmSide.LOCAL) localDir.path else remote.path

    val selectedEntries: List<FsEntry>
        get() = visibleEntries.filter { selection.contains(it.name) }

    val visibleNames: List<String>
        get() = visibleEntries.map { it.name }

    val busy: Boolean
        get() = job?.running ?: false
}
