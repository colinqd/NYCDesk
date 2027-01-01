package com.nycdesk.app.files

import java.io.File

/**
 * 本机侧导航与单步动作的共享实现（纯 JVM + 可注入的 SAF 后端）。
 *
 * 放在 files/ 而不是 View 里：View 只负责画，这里让「进目录/上一级/失败提示/SAF 与普通
 * 路径的分派」都能被 JVM 单测钉住（NYCD-512：本机侧要覆盖内部存储、SD 卡与 SAF 授权目录，
 * 读不到的路径必须给原因而不是空列表）。
 */

fun fmOpenLocal(state: FmPageState, store: LocalFileStore, dir: File) {
    fmClearSafState(state)
    state.localError = ""
    state.localDir = dir
    val result = runCatching { store.list(dir) }
    state.localEntries = result.getOrElse { error ->
        state.localError = fmDescribeLocalListError(error, dir)
        emptyList()
    }
    state.selection = state.selection.retained(state.localEntries.map { it.name })
}

fun fmLocalMkdir(state: FmPageState, store: LocalFileStore, saf: FmSafOps?, name: String): String? {
    if (state.inSaf) {
        val ops = saf ?: return "SAF 授权目录不可用"
        return ops.mkdir(state.localSafTree, state.localSafDocId, name)
    }
    val error = runCatching { store.makeDirectory(state.localDir, name) }.exceptionOrNull()
    return error?.let { fmDescribeError(it) }
}

fun fmLocalRename(
    state: FmPageState,
    store: LocalFileStore,
    saf: FmSafOps?,
    item: FsEntry,
    newName: String,
): String? {
    if (state.inSaf) {
        val ops = saf ?: return "SAF 授权目录不可用"
        return ops.rename(state.localSafTree, item.docId, newName)
    }
    val error = runCatching { store.rename(File(state.localDir, item.name), newName) }.exceptionOrNull()
    return error?.let { fmDescribeError(it) }
}

/** 批量删除的显式目标：在提交后台 worker 之前快照，删除期间导航不影响已排队的条目。 */
sealed class FmDeleteTarget {
    data class Local(val dir: File) : FmDeleteTarget()
    data class Saf(val treeUri: String, val ops: FmSafOps?) : FmDeleteTarget()
}

fun fmDeleteTargetOf(state: FmPageState): FmDeleteTarget =
    if (state.inSaf) {
        FmDeleteTarget.Saf(state.localSafTree, state.safOps)
    } else {
        FmDeleteTarget.Local(state.localDir)
    }

fun fmLocalDeleteOne(store: LocalFileStore, target: FmDeleteTarget, entry: FsEntry): String? {
    return when (target) {
        is FmDeleteTarget.Local -> runCatching {
            store.delete(File(target.dir, entry.name))
        }.exceptionOrNull()?.let { fmDescribeError(it) }
        is FmDeleteTarget.Saf -> {
            val ops = target.ops ?: return "SAF 授权目录不可用"
            ops.delete(target.treeUri, entry.docId)
        }
    }
}

fun fmLocalReload(state: FmPageState, store: LocalFileStore, saf: FmSafOps?) {
    if (state.inSaf) {
        if (saf != null) fmOpenSaf(state, saf, state.localSafDocId)
    } else {
        fmOpenLocal(state, store, state.localDir)
    }
}
