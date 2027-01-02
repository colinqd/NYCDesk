package com.nycdesk.app.view

import android.app.AlertDialog
import android.content.Context
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.FmSafOps
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.files.LocalFileStore
import org.junit.After
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowAlertDialog
import java.io.File

/**
 * 本机侧（普通目录与 SAF 授权目录）批量删除完成后的列表刷新（NYCD-512 follow-up）。
 *
 * 真机现场：SAF 里删除后手机文件系统已经删掉，界面仍残留旧行直到手动刷新——
 * FmActions.finish() 只调用 onLocalReload()，View 接线漏了 renderAll()。
 * 用真实 FileManagerView + 对话框 + 后台 worker 钉住「删除完成后列表立即不含旧行」。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
class FileManagerLocalRefreshTest {

    private class FakeSaf : FmSafOps {
        val tree = "content://example/tree/root"
        val children = mutableMapOf<String, MutableList<FsEntry>>()

        override fun rootDocId(treeUri: String): String = "root-doc"

        override fun list(treeUri: String, docId: String): List<FsEntry> = children[docId].orEmpty()

        override fun mkdir(treeUri: String, parentDocId: String, name: String): String? = null

        override fun rename(treeUri: String, docId: String, newName: String): String? = null

        override fun delete(treeUri: String, docId: String): String? {
            for (list in children.values) list.removeAll { it.docId == docId }
            return null
        }
    }

    private val tempDirs = mutableListOf<File>()

    @After
    fun cleanup() {
        tempDirs.forEach { it.deleteRecursively() }
    }

    private fun collectTexts(view: View, out: MutableList<String>) {
        if (view is TextView) out.add(view.text.toString())
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) collectTexts(view.getChildAt(i), out)
        }
    }

    private fun findViewByDesc(view: View, desc: String): View? {
        if (view.contentDescription?.toString() == desc) return view
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) {
                findViewByDesc(view.getChildAt(i), desc)?.let { return it }
            }
        }
        return null
    }

    private fun findButton(view: View, label: String): TextView? {
        if (view is TextView && view.text.toString() == label && view.isClickable) return view
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) {
                findButton(view.getChildAt(i), label)?.let { return it }
            }
        }
        return null
    }

    private fun confirmDeleteDialog() {
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        assertNotNull("删除必须先弹永久删除确认框", dialog)
        dialog!!.getButton(AlertDialog.BUTTON_POSITIVE).performClick()
    }

    private fun awaitGone(view: View, name: String) {
        val deadline = System.currentTimeMillis() + 3000
        var texts = mutableListOf<String>()
        while (System.currentTimeMillis() < deadline) {
            Shadows.shadowOf(Looper.getMainLooper()).idle()
            texts = mutableListOf()
            collectTexts(view, texts)
            if (texts.none { it.contains(name) }) return
            Thread.sleep(20)
        }
        assertTrue("删除后列表必须立即移除 $name，不能等手动刷新；实际列表：$texts", texts.none { it.contains(name) })
    }

    @Test
    fun safDeleteRemovesRowImmediately() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val saf = FakeSaf()
        saf.children["root-doc"] = mutableListOf(FsEntry("nycd512-b", 0L, true, 0L, "doc-b"))
        val view = FileManagerView(
            context = context,
            ui = Ui(context),
            store = LocalFileStore(),
            roots = listOf(FmRoot("授权目录：primary:NYCD-512-test", File(saf.tree), readable = true, treeUri = saf.tree)),
            saf = saf,
            onClose = {},
        )
        findViewByDesc(view, "进入 授权目录：primary:NYCD-512-test")!!.performClick()
        findViewByDesc(view, "选择 nycd512-b")!!.performClick()
        val delete = findButton(view, "删除")
        assertNotNull("选中 SAF 条目后删除按钮应可用", delete)
        assertTrue(delete!!.isEnabled)
        delete.performClick()
        confirmDeleteDialog()
        awaitGone(view, "nycd512-b")
        val texts = mutableListOf<String>()
        collectTexts(view, texts)
        assertTrue("删除后 SAF 目录应显示空提示，实际：$texts", texts.contains("这个目录是空的"))
    }

    @Test
    fun localDeleteRemovesRowImmediately() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val root = File(context.cacheDir, "fm-refresh-" + System.nanoTime()).apply { mkdirs() }
        tempDirs.add(root)
        val victim = File(root, "old-dir").apply { mkdirs() }
        val view = FileManagerView(
            context = context,
            ui = Ui(context),
            store = LocalFileStore(),
            roots = listOf(FmRoot("整机存储", root, readable = true)),
            onClose = {},
        )
        findViewByDesc(view, "进入 整机存储")!!.performClick()
        findViewByDesc(view, "选择 old-dir")!!.performClick()
        val delete = findButton(view, "删除")
        assertNotNull("选中本地条目后删除按钮应可用", delete)
        assertTrue(delete!!.isEnabled)
        delete.performClick()
        confirmDeleteDialog()
        awaitGone(view, "old-dir")
        assertFalse("本地目录必须真的被删掉", victim.exists())
        val texts = mutableListOf<String>()
        collectTexts(view, texts)
        assertTrue("删除后普通目录应显示空提示，实际：$texts", texts.contains("这个目录是空的"))
    }
}
