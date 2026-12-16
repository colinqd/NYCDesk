package com.nycdesk.app.files

import java.io.File
import java.util.concurrent.Executor
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/** 一条文件任务的结果；批量调度器只负责汇总，不把 UI 或文件系统细节塞进循环里。 */
private data class FmItemResult(
    val succeeded: Boolean = false,
    val skipped: Boolean = false,
    val cancelled: Boolean = false,
    val failure: FmFailure? = null,
)

/**
 * 本机批量文件动作。执行层只依赖 JVM Executor/文件模型，不依赖 Android Handler、View 或 Dialog。
 * UI 通过 mainExecutor 接收进度，通过 chooseConflict 注入冲突决策。
 */
class FmActions(
    private val state: FmPageState,
    private val store: LocalFileStore,
    private val mainExecutor: Executor,
    private val chooseConflict: (String) -> FmConflictAnswer,
    private val onStateChanged: () -> Unit,
    private val onLocalReload: () -> Unit,
) {
    private val worker: ExecutorService = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "nycdesk-fm").apply { isDaemon = true }
    }
    private val progress = FmProgressReporter(mainExecutor, state, onStateChanged)

    fun copySelection(targetDir: File) = transferSelection(targetDir, move = false)

    /** 移动按「完整复制成功 → 删除源」执行；复制失败时绝不删源。 */
    fun moveSelection(targetDir: File) = transferSelection(targetDir, move = true)

    private fun transferSelection(targetDir: File, move: Boolean) {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy) return
        if (!targetDir.isDirectory) {
            state.notice = "目标文件夹不可用，请重新选择"
            mainExecutor.execute { onStateChanged() }
            return
        }
        val sourceDir = state.localDir
        if (move && fmCanonicalPath(sourceDir) == fmCanonicalPath(targetDir)) {
            state.notice = "目标与当前位置相同，移动没有意义；如需复制，请使用「复制到…」"
            mainExecutor.execute { onStateChanged() }
            return
        }

        state.cancelled = false
        state.applyAll = null
        val kind = if (move) FmKind.MOVE else FmKind.COPY
        state.job = FmJob(kind, items.size)
        state.notice = ""
        mainExecutor.execute { onStateChanged() }
        worker.execute { runTransfer(items, sourceDir, targetDir, move, kind) }
    }

    private fun runTransfer(items: List<FsEntry>, sourceDir: File, targetDir: File, move: Boolean, kind: FmKind) {
        var succeeded = 0
        var skipped = 0
        var wasCancelled = false
        val failures = mutableListOf<FmFailure>()
        for ((index, entry) in items.withIndex()) {
            if (state.cancelled) {
                wasCancelled = true
                break
            }
            val result = transferOne(index, entry, sourceDir, targetDir, move)
            succeeded += if (result.succeeded) 1 else 0
            skipped += if (result.skipped) 1 else 0
            result.failure?.let(failures::add)
            if (result.cancelled) {
                wasCancelled = true
                break
            }
        }
        finish(FmSummary(kind, items.size, succeeded, skipped, failures, wasCancelled))
    }

    private fun transferOne(
        index: Int,
        entry: FsEntry,
        sourceDir: File,
        targetDir: File,
        move: Boolean,
    ): FmItemResult {
        val targetName = resolveTargetName(entry.name, targetDir) ?: return FmItemResult(skipped = true)
        val source = File(sourceDir, entry.name)
        progress.update(index, targetName, 0L, entry.size)
        val error = runCatching {
            store.copy(
                source = source,
                targetDir = targetDir,
                name = targetName,
                onBytes = { done, total ->
                    progress.update(index, targetName, done, total)
                },
                cancelled = { state.cancelled },
            )
        }.exceptionOrNull()
        if (error is FmCancelled) return FmItemResult(cancelled = true)
        if (error != null) return FmItemResult(failure = FmFailure(entry.name, fmDescribeError(error)))
        if (!move) return FmItemResult(succeeded = true)

        val deleteError = runCatching { store.delete(source) }.exceptionOrNull()
        return if (deleteError == null) {
            FmItemResult(succeeded = true)
        } else {
            FmItemResult(
                failure = FmFailure(
                    entry.name,
                    "已复制到目标，但源文件删除失败：${fmDescribeError(deleteError)}",
                ),
            )
        }
    }

    private fun resolveTargetName(original: String, targetDir: File): String? {
        if (!File(targetDir, original).exists()) return original
        val decision = state.applyAll?.let { FmConflictAnswer(it, applyToAll = true) }
            ?: chooseConflict(original)
        if (decision.applyToAll) state.applyAll = decision.policy
        return when (decision.policy) {
            FmConflict.SKIP -> null
            FmConflict.OVERWRITE -> original
            FmConflict.RENAME -> fmUniqueName(original) { File(targetDir, it).exists() }
        }
    }

    fun deleteSelection() {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy) return
        state.cancelled = false
        state.job = FmJob(FmKind.DELETE, items.size)
        state.notice = ""
        mainExecutor.execute { onStateChanged() }
        val directory = state.localDir
        worker.execute {
            var succeeded = 0
            var wasCancelled = false
            val failures = mutableListOf<FmFailure>()
            for ((index, entry) in items.withIndex()) {
                if (state.cancelled) {
                    wasCancelled = true
                    break
                }
                progress.update(index, entry.name, 0L, 0L)
                val error = runCatching { store.delete(File(directory, entry.name)) }.exceptionOrNull()
                if (error == null) succeeded++ else failures.add(FmFailure(entry.name, fmDescribeError(error)))
            }
            mainExecutor.execute { state.selection = state.selection.cleared() }
            finish(FmSummary(FmKind.DELETE, items.size, succeeded, failures = failures, cancelled = wasCancelled))
        }
    }

    fun cancel() {
        if (!state.busy) return
        state.cancelled = true
        mainExecutor.execute { onStateChanged() }
    }

    private fun finish(summary: FmSummary) {
        mainExecutor.execute {
            state.job = FmJob(summary.kind, summary.total, summary.succeeded, summary = summary)
            state.notice = summary.label()
            onStateChanged()
            onLocalReload()
        }
    }
}

 
private class FmProgressReporter(
    private val mainExecutor: Executor,
    private val state: FmPageState,
    private val onStateChanged: () -> Unit,
) {
    fun update(index: Int, name: String, done: Long, total: Long) {
        mainExecutor.execute {
            val current = state.job ?: return@execute
            state.job = current.copy(done = index, currentName = name, currentDone = done, currentTotal = total)
            onStateChanged()
        }
    }
}
