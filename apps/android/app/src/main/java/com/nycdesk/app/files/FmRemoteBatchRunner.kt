package com.nycdesk.app.files

import java.util.concurrent.Executor

/** 远端批量操作的串行调度器；协议发送由调用方注入，不依赖 Android UI。 */
class FmRemoteBatchRunner(
    private val state: FmPageState,
    private val childPath: (String, String) -> String,
    private val mainExecutor: Executor,
    private val generation: () -> Long,
    private val onStateChanged: () -> Unit,
    private val refreshRemote: () -> Unit,
) {
    fun run(
        kind: FmKind,
        items: List<FsEntry>,
        operation: (FsEntry, String, (String?) -> Unit) -> Unit,
    ) {
        if (items.isEmpty() || state.remoteBusy) return
        val startedAt = generation()
        state.cancelled = false
        state.remoteBusy = true
        state.notice = ""
        state.job = FmJob(kind, items.size)
        onStateChanged()

        val failures = mutableListOf<FmFailure>()
        var succeeded = 0
        var index = 0
        lateinit var next: () -> Unit
        next = {
            if (state.cancelled || index >= items.size) {
                state.remoteBusy = false
                val summary = FmSummary(
                    kind,
                    items.size,
                    succeeded,
                    failures = failures,
                    cancelled = state.cancelled,
                )
                state.job = FmJob(kind, items.size, succeeded, summary = summary)
                state.notice = summary.label()
                if (succeeded > 0) state.remoteSelection = state.remoteSelection.cleared()
                refreshRemote()
                onStateChanged()
            } else {
                val item = items[index]
                state.job = FmJob(kind, items.size, index, item.name)
                onStateChanged()
                index++
                operation(item, childPath(state.remote.path, item.name)) { error ->
                    mainExecutor.execute {
                        if (startedAt != generation()) return@execute
                        if (error == null) succeeded++ else failures.add(FmFailure(item.name, error))
                        next()
                    }
                }
            }
        }
        next()
    }
}
