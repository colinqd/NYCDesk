package com.nycdesk.app.view

import com.nycdesk.app.files.*
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 手机文件管理页的纯逻辑：目录在前、表头排序切换、Ctrl/Shift 多选、冲突三选一、
 * 批量进度与取消的文案。这一层不依赖 Android 框架，所以能直接跑（不需要 Robolectric）。
 */
class FileManagerModelTest {

    private fun file(name: String, size: Long = 10L, modified: Long = 0L) =
        FsEntry(name = name, size = size, isDir = false, modifiedMs = modified)

    private fun dir(name: String) = FsEntry(name = name, size = 0L, isDir = true)

    private val entries = listOf(
        file("b.txt", size = 300L),
        dir("z_dir"),
        file("a.txt", size = 100L),
        dir("a_dir"),
        file("c.txt", size = 200L),
    )

    @Test
    fun `目录恒在前，文件按名字升序`() {
        val sorted = fmSort(entries, FmSort())
        assertEquals(listOf("a_dir", "z_dir", "a.txt", "b.txt", "c.txt"), sorted.map { it.name })
    }

    @Test
    fun `点同一列切升降，换一列从升序开始`() {
        val bySize = FmSort(FmSortKey.SIZE)
        assertEquals(false, bySize.toggled(FmSortKey.SIZE).ascending)
        assertEquals(true, bySize.toggled(FmSortKey.SIZE).toggled(FmSortKey.SIZE).ascending)
        val byName = bySize.toggled(FmSortKey.NAME)
        assertEquals(FmSortKey.NAME, byName.key)
        assertEquals(true, byName.ascending)
    }

    @Test
    fun `大小降序时目录仍在最上面`() {
        val sorted = fmSort(entries, FmSort(FmSortKey.SIZE, ascending = false))
        assertEquals(listOf("a_dir", "z_dir", "b.txt", "c.txt", "a.txt"), sorted.map { it.name })
    }

    @Test
    fun `目录大小显示 — 而不是 0 B`() {
        assertEquals("—", fmSizeLabel(dir("d")))
        assertEquals("0 B", fmSizeLabel(file("f", size = 0L)))
    }

    @Test
    fun `Ctrl 追加、Shift 连选、全选与刷新剔除`() {
        val order = listOf("a", "b", "c", "d", "e")
        var selection = FmSelection().tap("a", order, ctrl = false, shift = false)
        assertEquals(1, selection.count)

        selection = selection.tap("c", order, ctrl = true, shift = false)
        assertEquals(setOf("a", "c"), selection.names)

        selection = selection.tap("e", order, ctrl = false, shift = true)
        assertEquals(setOf("c", "d", "e"), selection.names)

        val all = selection.all(order)
        assertEquals(5, all.count)
        assertEquals(setOf("a", "c"), all.retained(listOf("a", "c", "zzz")).names)
        assertEquals(setOf("d"), selection.retained(listOf("d")).names)
        assertEquals(0, selection.cleared().count)
    }

    @Test
    fun `冲突重命名从 (1) 开始试到没有重名的那个`() {
        val existing = setOf("a.txt", "a (1).txt", "a (2).txt")
        assertEquals("a (3).txt", fmUniqueName("a.txt") { it in existing })
        assertEquals("无扩展 (1)", fmUniqueName("无扩展") { false })
        assertEquals("archive.tar (1).gz", fmUniqueName("archive.tar.gz") { false })
    }

    @Test
    fun `批量进度文案带完成数与当前文件名；取消说清停在哪`() {
        val running = FmJob(FmKind.COPY, total = 120, done = 3, currentName = "a.txt")
        assertEquals("3/120 完成 · 正在复制 a.txt", running.label())
        assertNull(running.fraction)
        assertEquals(0.5f, FmJob(FmKind.COPY, 1, 0, "a", 50L, 100L).fraction)

        val summary = FmSummary(
            kind = FmKind.COPY,
            total = 120,
            succeeded = 117,
            skipped = 2,
            failures = listOf(FmFailure("bad.txt", "磁盘空间不足")),
        )
        assertEquals("完成 117/120 · 跳过 2 · 失败 1", summary.label())
        assertEquals("bad.txt：磁盘空间不足", summary.failures.single().label())

        assertEquals(
            "已取消（完成 3/120）",
            FmSummary(FmKind.COPY, 120, 3, cancelled = true).label(),
        )
    }

    @Test
    fun `手机路径：根不能再往上走，面包屑从根开始`() {
        assertEquals("/", FmPath.parent("/"))
        assertTrue(FmPath.atRoot("/"))
        assertEquals("/a/b", FmPath.child("/a", "b"))
        assertEquals("/a", FmPath.parent("/a/b"))
        assertEquals(listOf("/" to "/", "a" to "a", "b" to "a/b"), fmBreadcrumb("/a/b"))
    }

    @Test
    fun `被控端权限拒绝说的是下一步动作`() {
        assertTrue(fmDescribeRemoteError("FILE_ACCESS_DENIED").contains("上一级"))
        assertTrue(fmDescribeRemoteError("FILE_DENIED").contains("允许文件传输"))
        assertTrue(fmDescribeError(SecurityException("denied")).contains("没有权限"))
        assertTrue(fmDescribeError(java.io.IOException("ENOSPC: no space")).contains("磁盘空间不足"))
    }
    @Test
    fun `本机与被控端分别保留搜索排序与选择`() {
        val state = FmPageState(java.io.File("/tmp/nycdesk-fm"))
        state.localEntries = listOf(file("local-a.txt"), file("local-b.txt"))
        state.localQuery = "local"
        state.localSort = FmSort(FmSortKey.SIZE, ascending = false)
        state.localSelection = FmSelection(setOf("local-a.txt"), "local-a.txt")

        state.side = FmSide.REMOTE
        state.remote = FmRemoteSnapshot(
            path = ".",
            available = true,
            entries = listOf(file("remote-a.txt"), file("remote-b.txt")),
        )
        state.remoteQuery = "remote-b"
        state.remoteSort = FmSort(FmSortKey.TYPE)
        state.remoteSelection = FmSelection(setOf("remote-b.txt"), "remote-b.txt")

        assertEquals("remote-b", state.query)
        assertEquals(listOf("remote-b.txt"), state.visibleNames)
        assertEquals(FmSortKey.TYPE, state.sort.key)
        assertEquals(setOf("remote-b.txt"), state.selection.names)

        state.side = FmSide.LOCAL
        assertEquals("local", state.query)
        assertEquals(listOf("local-a.txt", "local-b.txt"), state.visibleNames)
        assertEquals(FmSortKey.SIZE, state.sort.key)
        assertEquals(setOf("local-a.txt"), state.selection.names)
    }

}
