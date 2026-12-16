package com.nycdesk.app.view

import android.os.Handler
import java.io.File
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/** 本机批量文件动作：后台执行、进度、取消、冲突处理与逐项失败汇总。 */
class FmActions(
    private val state: FmPageState,
    private val store: LocalFileStore,
    private val dialogs: FmDialogs,
    private val main: Handler,
    private val onStateChanged: () -> Unit,
    private val onLocalReload: () -> Unit,
) {
    private val worker: ExecutorService = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "nycdesk-fm").apply { isDaemon = true }
    }

    fun copySelection(targetDir: File) = transferSelection(targetDir, move = false)

    /** 移动按「完整复制成功 → 删除源」执行；复制失败时绝不删源。 */
    fun moveSelection(targetDir: File) = transferSelection(targetDir, move = true)

    private fun transferSelection(targetDir: File, move: Boolean) {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy) return
        if (!targetDir.isDirectory) {
            state.notice = "目标文件夹不可用，请重新选择"
            onStateChanged()
            return
        }
        val sourceDir = state.localDir
        val sameDirectory = canonical(sourceDir) == canonical(targetDir)
        if (sameDirectory) {
            state.notice = "目标与当前位置相同，请选择另一个文件夹"
            onStateChanged()
            return
        }

        state.cancelled = false
        state.applyAll = null
        state.job = FmJob(if (move) FmKind.MOVE else FmKind.COPY, items.size)
        state.notice = ""
        onStateChanged()
        worker.execute {
            var succeeded = 0
            var skipped = 0
            val failures = mutableListOf<FmFailure>()
            var wasCancelled = false
            val kind = if (move) FmKind.MOVE else FmKind.COPY

            for ((index, entry) in items.withIndex()) {
                if (state.cancelled) {
                    wasCancelled = true
                    break
                }
                val original = entry.name
                val source = File(sourceDir, original)
                var targetName = original

                if (File(targetDir, targetName).exists()) {
                    val policy = state.applyAll ?: run {
                        val answer = dialogs.chooseConflict(original, main)
                        if (answer.applyToAll) state.applyAll = answer.policy
                        answer.policy
                    }
                    when (policy) {
                        FmConflict.SKIP -> {
                            skipped++
                            continue
                        }
                        FmConflict.RENAME -> {
                            targetName = fmUniqueName(original) { File(targetDir, it).exists() }
                        }
                        FmConflict.OVERWRITE -> Unit
                    }
                }

                postJob(index, targetName, 0L, entry.size)
                val error = runCatching {
                    store.copy(
                        source = source,
                        targetDir = targetDir,
                        name = targetName,
                        onBytes = { done, total -> postJob(index, targetName, done, total) },
                        cancelled = { state.cancelled },
                    )
                }.exceptionOrNull()

                if (error is FmCancelled) {
                    wasCancelled = true
                    break
                }
                if (error != null) {
                    failures.add(FmFailure(original, fmDescribeError(error)))
                    continue
                }

                if (move) {
                    // 目标已经完整写入后才删除源；不能在 copy 抛错时误删源文件。
                    val deleteError = runCatching { store.delete(source) }.exceptionOrNull()
                    if (deleteError != null) {
                        failures.add(FmFailure(original, "已复制到目标，但源文件删除失败：${fmDescribeError(deleteError)}"))
                    } else {
                        succeeded++
                    }
                } else {
                    succeeded++
                }
            }
            finish(FmSummary(kind, items.size, succeeded, skipped, failures, wasCancelled))
        }
    }

    fun deleteSelection() {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy) return
        state.cancelled = false
        state.job = FmJob(FmKind.DELETE, items.size)
        state.notice = ""
        onStateChanged()
        val dir = state.localDir
        worker.execute {
            var succeeded = 0
            val failures = mutableListOf<FmFailure>()
            var wasCancelled = false
            for ((index, entry) in items.withIndex()) {
                if (state.cancelled) {
                    wasCancelled = true
                    break
                }
                postJob(index, entry.name, 0L, 0L)
                val error = runCatching { store.delete(File(dir, entry.name)) }.exceptionOrNull()
                if (error != null) failures.add(FmFailure(entry.name, fmDescribeError(error)))
                else succeeded++
            }
            main.post { state.selection = state.selection.cleared() }
            finish(FmSummary(FmKind.DELETE, items.size, succeeded, 0, failures, wasCancelled))
        }
    }

    fun cancel() {
        if (!state.busy) return
        state.cancelled = true
        onStateChanged()
    }

    private fun finish(summary: FmSummary) {
        main.post {
            state.job = FmJob(summary.kind, summary.total, summary.succeeded, "", 0L, 0L, summary)
            state.notice = summary.label()
            onStateChanged()
            onLocalReload()
        }
    }

    private fun postJob(index: Int, name: String, done: Long, total: Long) {
        main.post {
            val current = state.job ?: return@post
            state.job = current.copy(done = index, currentName = name, currentDone = done, currentTotal = total)
            onStateChanged()
        }
    }

    private fun canonical(file: File): String =
        runCatching { file.canonicalPath }.getOrElse { file.absolutePath }
}
