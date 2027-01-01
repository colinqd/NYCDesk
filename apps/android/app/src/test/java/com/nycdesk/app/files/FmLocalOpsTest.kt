package com.nycdesk.app.files

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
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
        val state = FmPageState(tmp.root)
        fmEnterSafRoot(state, saf, FmRoot("授权目录：x", File(saf.tree), readable = true, treeUri = saf.tree))
        val entry = FsEntry("a.txt", 1L, false, 0L, "doc-a")
        assertEquals(null, fmLocalMkdir(state, store, saf, "新目录"))
        assertEquals(null, fmLocalRename(state, store, saf, entry, "b.txt"))
        assertEquals(null, fmLocalDeleteOne(state, store, saf, entry))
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
}
