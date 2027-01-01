package com.nycdesk.app.view

import android.content.Context
import android.net.Uri
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.files.FileManagerPageController
import com.nycdesk.app.files.FileManagerPageHost
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.files.fmOnSafTreePicked
import com.nycdesk.app.net.FmRemoteOperations
import com.nycdesk.app.net.RemoteFileBrowser
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowToast
import java.io.File

/**
 * 全屏文件管理页的生命周期（NYCD-494）：打开时挂上「传输」区、标题栏「发送文件」只开选择器
 * 不关页、关闭时把状态回写给宿主（控制页 filesOpen 跟着回到关）。
 *
 * 为什么用真控件：`FileManagerPageController` 的接线错法是「lambda 传了但没挂进页面」或
 * 「关页没通知宿主」—— 两者都不会编译报错，只在真机上表现为传输区不见了 / 文件行状态停开。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
class FileManagerPageControllerTest {

    private class FakeHost(context: Context) : FileManagerPageHost {
        override val filePaneHostView: FrameLayout = FrameLayout(context)
        var opened = 0
        var closed = 0
        override fun remoteBrowserOrNull(): RemoteFileBrowser? = null
        override fun remoteOpsOrNull(): FmRemoteOperations? = null
        override fun note(text: String) = Unit
        override fun onFilesPageOpened() { opened += 1 }
        override fun onFilesPageClosed() { closed += 1 }
    }

    private fun collectTexts(view: View, out: MutableList<TextView>) {
        if (view is TextView) out.add(view)
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) collectTexts(view.getChildAt(i), out)
        }
    }

    private fun collectContentDescriptions(view: View, out: MutableList<String>) {
        view.contentDescription?.let { out.add(it.toString()) }
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) collectContentDescriptions(view.getChildAt(i), out)
        }
    }

    @Test
    fun openEmbedsTransferSectionSendKeepsPageOpenAndCloseReportsBackToHost() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val host = FakeHost(context)
        var sends = 0
        val transfer = LinearLayout(context).apply {
            addView(TextView(context).apply { text = "传输" })
        }
        val page = FileManagerPageController(host, context, Ui(context), { transfer }) { sends += 1 }

        assertFalse("没打开时 isOpen 必须为假", page.isOpen())
        page.openManager()
        assertTrue(page.isOpen())
        assertEquals("页面必须挂进宿主容器", 1, host.filePaneHostView.childCount)
        assertEquals("打开必须回写宿主（filesOpen 置真）", 1, host.opened)

        val texts = mutableListOf<TextView>()
        collectTexts(host.filePaneHostView.getChildAt(0), texts)
        assertTrue("文件管理页必须挂上「传输」区", texts.any { it.text.toString() == "传输" })
        val sendButton = texts.firstOrNull { it.text.toString() == FmChrome.SEND_FILE_LABEL }
        assertNotNull("标题栏必须有「发送文件」入口", sendButton)
        sendButton!!.performClick()
        assertEquals("「发送文件」必须接到 onSendFile", 1, sends)
        assertTrue("点「发送文件」不许关掉文件页（进度要画在页内传输区）", page.isOpen())

        page.closeManager()
        assertFalse(page.isOpen())
        assertEquals("关闭必须把页面从宿主摘掉", 0, host.filePaneHostView.childCount)
        assertEquals("关闭必须回写宿主（filesOpen 置假）", 1, host.closed)

        // 再次打开：同一个传输区从旧页面摘下后能重新挂进新页面（不能因已有父容器而崩）。
        page.openManager()
        assertTrue(page.isOpen())
        assertEquals(1, host.filePaneHostView.childCount)
        assertEquals(2, host.opened)
        page.closeManager()
        assertEquals(2, host.closed)
    }

    @Test
    fun safTreePickedRevealsRootsPageAndGivesFeedback() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val host = FakeHost(context)
        val page = FileManagerPageController(host, context, Ui(context)) { }
        page.openManager()
        val view = host.filePaneHostView.getChildAt(0) as FileManagerView
        val tree = "content://com.android.externalstorage.documents/tree/1234-ABCD%3ADocs"
        fmOnSafTreePicked(page, context, Uri.parse(tree))
        val texts = mutableListOf<TextView>()
        collectTexts(view, texts)
        assertTrue("选完授权目录必须切回位置页", texts.any { it.text.toString() == "存储位置" })
        assertNotNull("选完授权目录必须有 toast 反馈", ShadowToast.getTextOfLatestToast())
        page.closeManager()
    }

    @Test
    fun refreshingRootsPageKeepsSafRootEnterable() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val tree = "content://com.android.externalstorage.documents/tree/1234-ABCD%3ADocs"
        val view = FileManagerView(
            context = context,
            ui = Ui(context),
            store = LocalFileStore(),
            roots = listOf(FmRoot("授权目录：1234-ABCD:Docs", File(tree), readable = true, treeUri = tree)),
            onClose = {},
        )
        val texts = mutableListOf<TextView>()
        collectTexts(view, texts)
        val refresh = texts.firstOrNull { it.text.toString() == "刷新" }
        assertNotNull("路径条必须有刷新按钮", refresh)
        refresh!!.performClick()
        val descriptions = mutableListOf<String>()
        collectContentDescriptions(view, descriptions)
        assertTrue("SAF 根刷新后仍应是可进入状态：$descriptions", descriptions.any { it == "进入 授权目录：1234-ABCD:Docs" })
        assertFalse("SAF 根刷新后不能被标成需要授权：$descriptions", descriptions.any { it.contains("需要授权") })
    }

    @Test
    fun closingWithoutOpeningIsANoop() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val host = FakeHost(context)
        val page = FileManagerPageController(host, context, Ui(context)) { }
        page.closeManager()
        assertFalse(page.isOpen())
        assertEquals("没开过页就不该回写「已关闭」", 0, host.closed)
    }
}
