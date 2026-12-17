package com.nycdesk.app.files

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test

class FmRemoteBatchRunnerTest {
    @Test
    fun `root directory children use protocol relative paths without dot prefix`() {
        val state = FmPageState(File("."))
        state.remote = FmRemoteSnapshot(path = ".", available = true)
        var sentPath = ""
        val runner = FmRemoteBatchRunner(
            state = state,
            childPath = { parent, name -> if (parent.isEmpty() || parent == ".") name else "$parent/$name" },
            mainExecutor = java.util.concurrent.Executor { command -> command.run() },
            generation = { 0L },
            onStateChanged = {},
            refreshRemote = {},
        )

        runner.run(
            kind = FmKind.DELETE,
            items = listOf(FsEntry("report.txt", 10L, isDir = false)),
        ) { _, path, callback ->
            sentPath = path
            callback(null)
        }

        assertEquals("report.txt", sentPath)
        assertFalse(state.remoteBusy)
    }

    @Test
    fun `nested remote directory children preserve relative path segments`() {
        val state = FmPageState(File("."))
        state.remote = FmRemoteSnapshot(path = "Documents/Archive", available = true)
        var sentPath = ""
        val runner = FmRemoteBatchRunner(
            state = state,
            childPath = { parent, name -> if (parent.isEmpty() || parent == ".") name else "$parent/$name" },
            mainExecutor = java.util.concurrent.Executor { command -> command.run() },
            generation = { 0L },
            onStateChanged = {},
            refreshRemote = {},
        )

        runner.run(
            kind = FmKind.DELETE,
            items = listOf(FsEntry("report.txt", 10L, isDir = false)),
        ) { _, path, callback ->
            sentPath = path
            callback(null)
        }

        assertEquals("Documents/Archive/report.txt", sentPath)
        assertFalse(state.remoteBusy)
    }
}
