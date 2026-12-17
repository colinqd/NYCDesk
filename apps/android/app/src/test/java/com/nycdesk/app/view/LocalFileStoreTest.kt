package com.nycdesk.app.view

import com.nycdesk.app.files.FmCancelled
import com.nycdesk.app.files.LocalFileStore
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File

/**
 * 本机侧动作落在真实临时目录上：要验证的正是「真的建出来了 / 真的删掉了 / 取消不留半截」，
 * 用假文件系统测不到这几条。临时目录带唯一前缀，tearDown 无条件删除（失败路径也要删）。
 */
class LocalFileStoreTest {

    private lateinit var root: File
    private val store = LocalFileStore()

    @Before
    fun setUp() {
        root = File(System.getProperty("java.io.tmpdir"), "nycdesk-fm-" + System.nanoTime())
        require(root.mkdirs()) { "无法创建临时目录" }
    }

    @After
    fun tearDown() {
        root.deleteRecursively()
    }

    @Test
    fun `不可读或不存在的目录不能伪装成空目录`() {
        val missing = File(root, "missing")
        val missingError = runCatching { store.list(missing) }.exceptionOrNull()
        assertTrue(missingError is java.io.FileNotFoundException)

        val regularFile = File(root, "not-a-directory").apply { writeText("x") }
        val notDirectoryError = runCatching { store.list(regularFile) }.exceptionOrNull()
        assertTrue(notDirectoryError is java.io.IOException)
    }

    @Test
    fun `覆盖不会用文件替换目录或用目录替换文件`() {
        val sourceFile = File(root, "report.txt").apply { writeText("new") }
        val targetDir = File(root, "target").apply { mkdirs() }
        val directoryTarget = File(targetDir, "report.txt").apply { mkdirs() }
        File(directoryTarget, "keep.txt").writeText("keep")

        val fileOverDirectory = runCatching {
            store.copy(sourceFile, targetDir, "report.txt")
        }.exceptionOrNull()
        assertTrue(fileOverDirectory is IllegalArgumentException)
        assertEquals("keep", File(directoryTarget, "keep.txt").readText())

        val sourceDirectory = File(root, "folder").apply { mkdirs() }
        File(sourceDirectory, "inside.txt").writeText("inside")
        val fileTarget = File(targetDir, "folder").apply { writeText("keep file") }
        val directoryOverFile = runCatching {
            store.copy(sourceDirectory, targetDir, "folder")
        }.exceptionOrNull()
        assertTrue(directoryOverFile is IllegalArgumentException)
        assertEquals("keep file", fileTarget.readText())
    }

    @Test
    fun `创建与复制目标拒绝路径穿越名称`() {
        val source = File(root, "safe.txt").apply { writeText("safe") }
        val target = File(root, "out").apply { mkdirs() }

        val copyError = runCatching { store.copy(source, target, "../escape.txt") }.exceptionOrNull()
        assertTrue(copyError is IllegalArgumentException)
        assertFalse(File(root.parentFile, "escape.txt").exists())
    }

    @Test
    fun `建目录、重命名、删除都真的落在磁盘上`() {
        val created = store.makeDirectory(root, "docs")
        assertTrue(created.isDirectory)

        runCatching { store.makeDirectory(root, "docs") }
            .onSuccess { throw AssertionError("同名目录必须被拒绝") }

        val file = File(root, "a.txt").apply { writeText("x") }
        val renamed = store.rename(file, "b.txt")
        assertFalse(file.exists())
        assertTrue(renamed.exists())

        val tree = File(created, "inner").apply { mkdirs() }
        File(tree, "deep.txt").writeText("deep")
        store.delete(created)
        assertFalse(created.exists())
    }

    @Test
    fun `复制文件：进度回调单调递增到最后一块`() {
        val source = File(root, "big.bin").apply { writeBytes(ByteArray(200 * 1024) { 1 }) }
        val targetDir = File(root, "out").apply { mkdirs() }
        var lastDone = 0L
        var lastTotal = 0L
        val copied = store.copy(source, targetDir, "big.bin", onBytes = { done, total ->
            assertTrue("进度不许回退", done >= lastDone)
            lastDone = done
            lastTotal = total
        })
        assertEquals(200L * 1024, copied.length())
        assertEquals(200L * 1024, lastDone)
        assertEquals(200L * 1024, lastTotal)
    }

    @Test
    fun `中途取消：不留下半截文件`() {
        val source = File(root, "huge.bin").apply { writeBytes(ByteArray(256 * 1024) { 2 }) }
        val targetDir = File(root, "out").apply { mkdirs() }
        var chunks = 0
        val failure = runCatching {
            store.copy(source, targetDir, "huge.bin", onBytes = { _, _ -> chunks++ }, cancelled = {
                chunks >= 1
            })
        }.exceptionOrNull()
        assertTrue(failure is FmCancelled)
        assertFalse(File(targetDir, "huge.bin").exists())
    }

    @Test
    fun `复制目录：整棵复制过来，文件名与层级不变`() {
        val source = File(root, "tree").apply { mkdirs() }
        File(source, "inner").mkdirs()
        File(source, "inner/deep.txt").writeText("deep")
        File(source, "top.txt").writeText("top")
        val targetDir = File(root, "out").apply { mkdirs() }

        store.copy(source, targetDir, "tree")
        assertTrue(File(targetDir, "tree/top.txt").exists())
        assertTrue(File(targetDir, "tree/inner/deep.txt").exists())
    }

    @Test
    fun `复制到自己被拒绝：源文件一个字节都不许变`() {
        val source = File(root, "keep.txt").apply { writeText("原始内容") }
        val failure = runCatching { store.copy(source, root, "keep.txt") }.exceptionOrNull()
        assertTrue("必须拒绝同位置的复制：$failure", failure is IllegalArgumentException)
        assertEquals("原始内容", source.readText())
    }

    @Test
    fun `复制目录到自己的子目录被拒绝`() {
        val source = File(root, "tree").apply { mkdirs() }
        File(source, "sub").mkdirs()
        File(source, "top.txt").writeText("top")
        val failure = runCatching { store.copy(source, File(source, "sub"), "tree") }.exceptionOrNull()
        assertTrue("必须拒绝往自己的子目录里复制：$failure", failure is IllegalArgumentException)
        assertFalse(File(source, "sub/tree").exists())
    }

    @Test
    fun `列目录：目录大小记 0，文件记真实字节`() {
        File(root, "a.txt").writeText("hello")
        File(root, "sub").mkdirs()
        val listed = store.list(root)
        assertEquals(2, listed.size)
        val file = listed.single { it.name == "a.txt" }
        assertEquals(5L, file.size)
        assertFalse(file.isDir)
        assertTrue(listed.single { it.name == "sub" }.isDir)
    }
    @Test
    fun `覆盖过程中取消不会破坏目标原文件`() {
        val source = File(root, "source.bin").apply { writeBytes(ByteArray(256 * 1024) { 7 }) }
        val targetDir = File(root, "out").apply { mkdirs() }
        val target = File(targetDir, "source.bin").apply { writeText("原目标内容") }
        var chunks = 0
        val failure = runCatching {
            store.copy(source, targetDir, "source.bin", onBytes = { _, _ -> chunks++ }, cancelled = {
                chunks >= 1
            })
        }.exceptionOrNull()

        assertTrue(failure is FmCancelled)
        assertEquals("原目标内容", target.readText())
        assertTrue(targetDir.listFiles().orEmpty().none { it.name.startsWith(".nycdesk-copy-") })
        assertTrue(targetDir.listFiles().orEmpty().none { it.name.startsWith(".nycdesk-backup-") })
    }

    @Test
    fun `完整覆盖成功后才替换旧目标`() {
        val source = File(root, "source.txt").apply { writeText("新内容") }
        val targetDir = File(root, "out").apply { mkdirs() }
        val target = File(targetDir, "source.txt").apply { writeText("旧内容") }

        store.copy(source, targetDir, "source.txt")

        assertEquals("新内容", target.readText())
        assertTrue(targetDir.listFiles().orEmpty().none { it.name.startsWith(".nycdesk-") })
    }

    @Test
    fun `创建与重命名拒绝路径穿越和非法基名`() {
        val outside = File(root.parentFile, "nycdesk-outside-${System.nanoTime()}")
        val mkdirFailure = runCatching { store.makeDirectory(root, "../${outside.name}") }.exceptionOrNull()
        assertTrue(mkdirFailure is IllegalArgumentException)
        assertFalse(outside.exists())

        val source = File(root, "safe.txt").apply { writeText("safe") }
        val renameFailure = runCatching { store.rename(source, "../outside.txt") }.exceptionOrNull()
        assertTrue(renameFailure is IllegalArgumentException)
        assertTrue(source.exists())

        val dotFailure = runCatching { store.makeDirectory(root, "..") }.exceptionOrNull()
        assertTrue(dotFailure is IllegalArgumentException)
    }

}
