package com.nycdesk.app.view

import com.nycdesk.app.files.FmFailure
import com.nycdesk.app.files.FmKind
import com.nycdesk.app.files.FmSummary
import com.nycdesk.app.files.fmUniqueName

import com.nycdesk.app.files.FmCancelled
import com.nycdesk.app.files.FmPageState
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.files.FmJob
import com.nycdesk.app.files.FmConflict
import com.nycdesk.app.files.fmDeleteTargetOf
import com.nycdesk.app.files.fmDescribeError
import com.nycdesk.app.files.fmLocalDeleteOne

import android.os.Handler
import java.io.File
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/**
 * 本机侧的批量动作：复制与删除的编排（进度、取消、冲突、逐条失败）。
 *
 * 动作跑在一条后台线程上，进度与结局 post 回主线程；取消是**执行侧在块之间检查**的
 * （见 LocalFileStore.copy），不是界面事后把进度条画到 100%。
 *
 * 跨机复制/远端删除不在这一层：那要走会话（能力层 NYCD-264），没接入时界面把按钮变灰。
 */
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

    fun copySelection(targetDir: File) {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy || state.inSaf) return
        if (!targetDir.isDirectory) return
        state.cancelled = false
        state.applyAll = null
        state.job = FmJob(FmKind.COPY, items.size)
        onStateChanged()
        val sourceDir = state.localDir
        worker.execute {
            var succeeded = 0
            var skipped = 0
            val failures = mutableListOf<FmFailure>()
            var wasCancelled = false
            for ((index, entry) in items.withIndex()) {
                if (state.cancelled) {
                    wasCancelled = true
                    break
                }
                val original = entry.name
                val source = File(sourceDir, original)
                var name = original
                if (File(targetDir, name).exists()) {
                    val answer = dialogs.chooseConflict(original, main)
                    if (answer.applyToAll) state.applyAll = answer.policy
                    when (answer.policy) {
                        FmConflict.SKIP -> {
                            skipped++
                            continue
                        }
                        FmConflict.RENAME -> name = fmUniqueName(original) { File(targetDir, it).exists() }
                        FmConflict.OVERWRITE -> Unit
                    }
                }
                postJob(index, name, 0L, entry.size)
                val error = runCatching {
                    store.copy(
                        source = source,
                        targetDir = targetDir,
                        name = name,
                        onBytes = { done, total -> postJob(index, name, done, total) },
                        cancelled = { state.cancelled },
                    )
                }.exceptionOrNull()
                if (error is FmCancelled) {
                    wasCancelled = true
                    break
                }
                if (error != null) {
                    failures.add(FmFailure(original, fmDescribeError(error)))
                } else {
                    succeeded++
                }
            }
            finish(FmSummary(FmKind.COPY, items.size, succeeded, skipped, failures, wasCancelled))
        }
    }

    fun deleteSelection() {
        val items = state.selectedEntries
        if (items.isEmpty() || state.busy) return
        val target = fmDeleteTargetOf(state)
        state.cancelled = false
        state.job = FmJob(FmKind.DELETE, items.size)
        onStateChanged()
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
                val error = fmLocalDeleteOne(store, target, entry)
                if (error != null) {
                    failures.add(FmFailure(entry.name, error))
                } else {
                    succeeded++
                }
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
}
