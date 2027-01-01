package com.nycdesk.app.files

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/**
 * 本机侧导航/动作与 SAF 授权目录的分派（NYCD-512）：用假 SAF 后端 + 真实临时目录，
 * 钉住「读不到的目录给原因而不是空列表」「SAF 进出/上一级/新建/改名/删除」「顶栏路径文案」。
 */
class FmLocalOpsTest {

    @get:Rule
    val tmp = TemporaryFolder()

    private val store = LocalFileStore()

    private class FakeSaf : FmSafOps {
        val tree = "content://example/tree/root"
        val children = mutableMapOf<String, MutableList<FsEntry>>()
        val calls = mutableListOf<String>()
        var listError: Throwable? = null

        override fun rootDocId(treeUri: String): String = "root-doc"

        override fun list(treeUri: String, docId: String): List<FsEntry> {
            calls.add("list:$docId")
            listError?.let { throw it }
            return children[docId].orEmpty()
        }

        override fun mkdir(treeUri: String, parentDocId: String, name: String): String? {
            calls.add("mkdir:$parentDocId/$name")
            return null
        }

        override fun rename(treeUri: String, docId: String, newName: String): String? {
            calls.add("rename:$docId->$newName")
            return null
        }

        override fun delete(treeUri: String, docId: String): String? {
            calls.add("delete:$docId")
            return null
        }
    }

    @Test
    fun openLocalOnMissingDirectoryReportsErrorInsteadOfEmptyList() {
        val state = FmPageState(tmp.root)
        val missing = File(tmp.root, "not-there")
        fmOpenLocal(state, store, missing)
        assertTrue(state.localEntries.isEmpty())
        assertTrue("读不到的目录必须有原因：${state.localError}", state.localError.isNotEmpty())
        assertTrue(state.localError.contains(missing.path))
    }

    @Test
    fun openLocalListsReadableDirectoryWithoutError() {
        val dir = tmp.newFolder("readable")
        File(dir, "a.txt").writeText("hello")
        val state = FmPageState(dir)
        fmOpenLocal(state, store, dir)
        assertEquals("", state.localError)
        assertEquals(listOf("a.txt"), state.localEntries.map { it.name })
    }

    @Test
    fun safTreeEnterChildUpAndLeave() {
        val saf = FakeSaf()
        saf.children["root-doc"] = mutableListOf(FsEntry("Docs", 0L, true, 0L, "doc-docs"))
        saf.children["doc-docs"] = mutableListOf(FsEntry("a.txt", 3L, false, 0L, "doc-a"))
        val state = FmPageState(tmp.root)
        val root = FmRoot("授权目录：primary", File(saf.tree), readable = true, treeUri = saf.tree)
        fmEnterSafRoot(state, saf, root)
        assertTrue(state.inSaf)
        assertFalse(state.atRootList)
        assertEquals(listOf("Docs"), state.localEntries.map { it.name })
        assertEquals("SAF：授权目录：primary", fmChromePath(state))

        assertTrue(fmSafEnter(state, saf, state.localEntries.single()))
        assertEquals("doc-docs", state.localSafDocId)
        assertEquals(listOf("a.txt"), state.localEntries.map { it.name })
        assertEquals("SAF：授权目录：primary/Docs", fmChromePath(state))

        assertTrue(fmSafUp(state, saf))
        assertEquals("root-doc", state.localSafDocId)
        assertTrue(state.inSaf)

        assertTrue(fmSafUp(state, saf))
        assertFalse(state.inSaf)
        assertTrue(state.atRootList)
    }

    @Test
    fun safListFailureShowsReason() {
        val saf = FakeSaf()
        saf.listError = java.io.IOException("没有权限读取这个 SAF 授权目录")
        val state = FmPageState(tmp.root)
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        assertTrue(state.localEntries.isEmpty())
        assertTrue(state.localError.contains("没有权限读取"))
    }

    @Test
    fun localActionsDispatchToSafWhenInsideSaf() {
        val saf = FakeSaf()
        val state = FmPageState(tmp.root).apply { safOps = saf }
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        val entry = FsEntry("a.txt", 1L, false, 0L, "doc-a")
        assertEquals(null, fmLocalMkdir(state, store, saf, "新目录"))
        assertEquals(null, fmLocalRename(state, store, saf, entry, "b.txt"))
        assertEquals(null, fmLocalDeleteOne(store, fmDeleteTargetOf(state), entry))
        assertEquals(
            listOf("list:root-doc", "mkdir:root-doc/新目录", "rename:doc-a->b.txt", "delete:doc-a"),
            saf.calls,
        )
    }

    @Test
    fun chromePathShowsDriveListAndDrivePaths() {
        val state = FmPageState(tmp.root)
        state.side = FmSide.REMOTE
        state.remote = FmRemoteSnapshot(path = ".", root = "", available = true)
        assertEquals("此电脑", fmChromePath(state))
        state.remote = FmRemoteSnapshot(path = "C:", root = "", available = true)
        assertEquals("C:", fmChromePath(state))
        state.remote = FmRemoteSnapshot(path = "C:/Users/DHL", root = "", available = true)
        assertEquals("C:/Users/DHL", fmChromePath(state))
        // 显式目录根（--browse-root）：应答 root 是允许根，子目录拼接显示。
        state.remote = FmRemoteSnapshot(path = ".", root = "C:\\Users\\DHL", available = true)
        assertEquals("C:\\Users\\DHL", fmChromePath(state))
        state.remote = FmRemoteSnapshot(path = "Documents", root = "C:\\Users\\DHL", available = true)
        assertEquals("C:\\Users\\DHL/Documents", fmChromePath(state))
    }

    @Test
    fun localListErrorTextMentionsWhereAndNextStep() {
        val dir = File(tmp.root, "blocked")
        val text = fmDescribeLocalListError(SecurityException("denied"), dir)
        assertNotNull(text)
        assertTrue(text.contains("没有权限"))
        assertTrue(text.contains(dir.path))
        assertTrue(text.contains("位置"))
    }

    @Test
    fun deleteSnapshotKeepsOriginalDirectoryWhenNavigatingDuringDelete() {
        val oldDir = tmp.newFolder("old-dir")
        val newDir = tmp.newFolder("new-dir")
        val oldFile = File(oldDir, "same.txt").apply { writeText("old") }
        val newFile = File(newDir, "same.txt").apply { writeText("new") }
        val state = FmPageState(oldDir)
        fmOpenLocal(state, store, oldDir)
        val target = fmDeleteTargetOf(state)
        // 删除排队后用户点了「上一级」/进入别的目录：worker 必须仍删提交时的目录。
        fmOpenLocal(state, store, newDir)
        val entry = FsEntry("same.txt", 3L, false, 0L)
        assertNull(fmLocalDeleteOne(store, target, entry))
        assertFalse("原目录的同名条目必须被删", oldFile.exists())
        assertTrue("新目录的同名条目绝不能被误删", newFile.exists())
    }

    @Test
    fun deleteSnapshotKeepsOriginalSafTreeWhenLeavingSafForLocal() {
        val saf = FakeSaf()
        val localDir = tmp.newFolder("local-dir")
        val localFile = File(localDir, "a.txt").apply { writeText("local") }
        val state = FmPageState(tmp.root).apply { safOps = saf }
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        val target = fmDeleteTargetOf(state)
        // 删除期间按「位置」再进普通目录：后续条目仍删旧 SAF 树，不落到新目录。
        state.startRootList()
        fmOpenLocal(state, store, localDir)
        assertFalse(state.inSaf)
        val entry = FsEntry("a.txt", 1L, false, 0L, "doc-a")
        assertNull(fmLocalDeleteOne(store, target, entry))
        assertTrue("普通目录里的同名文件不能被 SAF 删除误伤", localFile.exists())
        assertTrue("应删的是提交时快照的旧 SAF 树里的 doc", saf.calls.contains("delete:doc-a"))
    }

    @Test
    fun deleteSnapshotKeepsOriginalLocalDirWhenEnteringSaf() {
        val saf = FakeSaf()
        val localDir = tmp.newFolder("local-before-saf")
        val localFile = File(localDir, "a.txt").apply { writeText("local") }
        val state = FmPageState(tmp.root)
        fmOpenLocal(state, store, localDir)
        val target = fmDeleteTargetOf(state)
        // 删除期间进入 SAF：后续条目仍删普通目录，不能调到 SAF 的 delete。
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        val before = saf.calls.size
        val entry = FsEntry("a.txt", 1L, false, 0L, "doc-a")
        assertNull(fmLocalDeleteOne(store, target, entry))
        assertFalse(localFile.exists())
        assertEquals("进入 SAF 后不能改用 SAF 后端删旧目录条目", before, saf.calls.size)
    }

    @Test
    fun safToRootsToLocalRootClearsSafStateAndUsesLocalActions() {
        val saf = FakeSaf()
        saf.children["root-doc"] = mutableListOf(FsEntry("Docs", 0L, true, 0L, "doc-docs"))
        val localDir = tmp.newFolder("plain")
        File(localDir, "note.txt").writeText("hi")
        val state = FmPageState(tmp.root).apply { safOps = saf }
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        assertTrue(state.inSaf)
        // SAF → 位置：清空 SAF 字段，不再以旧 SAF 路径显示。
        state.startRootList()
        assertFalse(state.inSaf)
        assertTrue(state.localSafTree.isEmpty())
        assertTrue(state.localSafDocId.isEmpty())
        assertTrue(state.localSafTrail.isEmpty())
        assertEquals("存储位置", fmChromePath(state))
        // 位置 → 普通本地根：走普通列表/动作，不再进 SAF 分支。
        state.localRoot = localDir
        state.atRootList = false
        fmOpenLocal(state, store, localDir)
        assertFalse(state.inSaf)
        assertEquals(localDir.path, fmChromePath(state))
        assertEquals(listOf("note.txt"), state.localEntries.map { it.name })
        val safCallsBefore = saf.calls.size
        assertNull(fmLocalMkdir(state, store, saf, "新目录"))
        assertTrue(File(localDir, "新目录").isDirectory)
        assertNull(fmLocalDeleteOne(store, fmDeleteTargetOf(state), state.localEntries.single()))
        assertFalse(File(localDir, "note.txt").exists())
        assertEquals("普通根的动作不能打到旧 SAF 树", safCallsBefore, saf.calls.size)
        // 另一条出口：即使没经过位置页，进入普通目录也要清 SAF 状态。
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        assertTrue(state.inSaf)
        fmOpenLocal(state, store, localDir)
        assertFalse(state.inSaf)
        assertEquals(localDir.path, fmChromePath(state))
    }
}
