package com.nycdesk.app.files

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/**
 * 本机侧位置表（LocalRoots.kt）：纯 JVM 判定，直接用真实临时目录。
 *
 * 现场背景（2026-12-16）：旧版把应用专属目录当根，「上一级」会走进 Android 11+ 不允许
 * 列举的 `Android/data` —— 列表为空，用户读成「到根就没有目录了」。这里钉住三条：
 * 去重、现场探测、上一级不越界。
 */
class LocalRootsTest {
    @get:Rule
    val tmp = TemporaryFolder()

    @Test
    fun canListProbesRealReadability() {
        val dir = tmp.newFolder("dir")
        dir.listFiles() // 触发目录真实存在
        assertTrue(fmCanList(dir))
        val missing = File(dir, "不存在")
        assertFalse("不存在的路径列不了", fmCanList(missing))
        val file = File(dir, "f.txt").apply { writeText("x") }
        assertFalse("文件不是可列举的目录", fmCanList(file))
    }

    @Test
    fun dedupeRootsByRealPathKeepsFirstLabel() {
        val real = tmp.newFolder("real")
        val alias = real.canonicalFile
        val roots = listOf(
            FmRoot("下载", real),
            FmRoot("别名", alias),
            FmRoot("另一个", tmp.newFolder("other")),
        )
        val deduped = fmDedupeRoots(roots)
        assertEquals(2, deduped.size)
        assertEquals("下载", deduped[0].label)
        assertEquals("另一个", deduped[1].label)
    }

    /** 不存在的目录不入表（它不是被锁，是从来没有过）：挂着「要授权」的说明是误导。 */
    @Test
    fun usableRootsDropMissingDirectories() {
        val existing = tmp.newFolder("documents-exists")
        val missing = File(existing.parent, "Documents-没有这个目录")
        val roots = fmUsableRoots(
            listOf(
                FmRoot("存在", existing, readable = false), // 可读性由成型时的现场探测重算
                FmRoot("文档", missing),
                FmRoot("下载", tmp.newFolder("download")),
            ),
        )
        assertEquals(2, roots.size)
        assertEquals(listOf("存在", "下载"), roots.map { it.label })
        assertTrue("留下的都是真实存在的目录", roots.all { it.dir.exists() })
    }

    @Test
    fun upWithinNeverLeavesTheRoot() {
        val root = tmp.newFolder("root")
        val child = File(root, "a").apply { mkdirs() }
        val grandchild = File(child, "b").apply { mkdirs() }
        // 深层逐级往上，都落在根以内。
        assertEquals(child, fmUpWithin(root, grandchild))
        assertEquals(root, fmUpWithin(root, child))
        // 根本身没有上一级：界面据此回「存储位置」页，而不是走到根之外。
        assertNull(fmUpWithin(root, root))
        // 根之外（兄弟目录、根的父目录）也不走。
        val outside = tmp.newFolder("outside")
        assertNull(fmUpWithin(root, outside))
        assertNull(fmUpWithin(root, root.parentFile))
    }

    @Test
    fun volumeRootDerivedFromAppExternalFilesDir() {
        val volume = tmp.newFolder("storage", "1234-ABCD")
        val files = File(volume, "Android/data/com.nycdesk.app/files").apply { mkdirs() }
        assertEquals(volume, fmVolumeRootOf(files))
        // 应用私有目录（不在 Android/data 结构里）推不出存储卷。
        val privateDir = tmp.newFolder("data", "user", "0", "com.nycdesk.app", "files")
        assertNull(fmVolumeRootOf(privateDir))
    }

    @Test
    fun removableRootCandidatesExcludePrimaryAndDedupe() {
        val primary = tmp.newFolder("primary")
        val sd = tmp.newFolder("sd")
        val sdFiles = File(sd, "Android/data/com.nycdesk.app/files").apply { mkdirs() }
        val primaryFiles = File(primary, "Android/data/com.nycdesk.app/files").apply { mkdirs() }
        val candidates = fmRemovableRootCandidates(primary, listOf<File?>(primaryFiles, sdFiles, sdFiles, null))
        assertEquals(1, candidates.size)
        assertEquals(sd.canonicalFile, candidates[0].dir.canonicalFile)
        assertEquals("存储卡", candidates[0].label)
    }

    @Test
    fun safTreeRootNoteAndDisplayName() {
        val tree = "content://com.android.externalstorage.documents/tree/primary%3ADocuments"
        val root = FmRoot("授权目录：primary:Documents", File(tree), readable = true, treeUri = tree)
        val note = fmRootNote(root)
        assertTrue("SAF 根说明要标明授权目录：$note", note.contains("SAF"))
        assertTrue(note.contains("primary:Documents"))
        assertEquals("primary:Documents", fmSafTreeDisplay(tree))
        assertEquals("1234-ABCD", fmSafTreeDisplay("content://x/tree/1234-ABCD/document/foo"))
    }

    @Test
    fun refreshingRootsKeepsSafRootReadable() {
        val tree = "content://com.android.externalstorage.documents/tree/1234-ABCD%3ADocs"
        val saf = FmRoot("授权目录：1234-ABCD:Docs", File(tree), readable = true, treeUri = tree)
        val existing = tmp.newFolder("exists")
        val missing = File(tmp.root, "gone")
        val refreshed = fmRefreshRootReadability(
            listOf(saf, FmRoot("存在", existing, readable = false), FmRoot("不存在", missing, readable = true)),
        )
        assertEquals(saf, refreshed[0])
        assertTrue("SAF 根刷新后仍可进入", refreshed[0].readable)
        assertTrue(refreshed[1].readable)
        assertFalse(refreshed[2].readable)
    }

    @Test
    fun rootNoteExplainsAuthorizationForUnreadableRoot() {
        val dir = tmp.newFolder("note")
        val readable = FmRoot("下载", dir, readable = true)
        assertTrue(fmRootNote(readable).contains(dir.path))
        val unreadable = FmRoot("整机存储", dir, readable = false)
        val note = fmRootNote(unreadable)
        assertTrue("要给出能照着做的指引", note.contains("所有文件访问"))
        assertTrue(note.contains("系统设置"))
    }
}
