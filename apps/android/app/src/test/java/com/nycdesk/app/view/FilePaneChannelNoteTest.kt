package com.nycdesk.app.view

import android.content.Context
import android.content.Intent
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.files.FilePaneController
import com.nycdesk.app.files.FilePaneHost
import com.nycdesk.app.net.FileTransferController
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/**
 * 文件面板上那行「文件通道已连接 / 已退回会话通道」（2026-12-22 真机 P0）。
 *
 * 现场形态：`channelNote` 是面板**第一次被打开时**才建的，而公告与拨号结果都在会话开始
 * 那一刻就定了 —— 那时面板还不存在。原来的 `renderFileChannel` 开头就是
 * `val note = channelNote ?: return`，于是这行字**永远**写不进去：真机上打开文件面板，
 * 既没有「已连接」也没有「已退回会话通道」，用户完全看不出文件走的是哪条连接。
 *
 * 为什么必须有一条真控件的用例：这条判据的输入是「写的时候控件在不在」，
 * 只断言源码里有 `renderFileChannel` 是测不出来的 —— 那正是原来漏掉它的原因。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class FilePaneChannelNoteTest {

    private companion object {
        const val CONNECTED = "文件通道已连接（文件不再占用画面链路）"
        const val FALLBACK = "文件通道连不上（timeout），已退回会话通道"
    }

    private class FakeHost(private val ctx: Context) : FilePaneHost {
        override val fileExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
            Thread(r, "file-pane-test-executor").apply { isDaemon = true }
        }
        override fun dp(value: Int): Int = value
        override fun barButton(label: String, onClick: () -> Unit): TextView =
            TextView(ctx).apply { text = label }
        override fun sheetContainer(title: String, closeDescription: String): LinearLayout =
            LinearLayout(ctx)
        override fun scrollBody(content: View): ScrollView =
            ScrollView(ctx).apply { addView(content) }
        override fun postUi(block: () -> Unit) = block()
        override fun showFileOverlay() = Unit
        override fun startPickFile(intent: Intent, requestCode: Int) = Unit
        override fun transferController(): FileTransferController? = null
        override fun fileRejection(detail: String) = Unit
        override fun onFilePaneUpdated() = Unit
    }

    /**
     * 每条用例自己起的线程池必须收掉。
     *
     * `Executors.newSingleThreadExecutor()` 起的是**非守护**线程：不收就会把 Robolectric 的
     * 沙箱类加载器一直吊着，而沙箱里那套 JCA / Security 状态会跟着活到整轮结束 ——
     * 实测形态是**别的** TLS 用例开始报 `CertificateException`（期望 `SignatureException`）。
     * 一条用例漏一个线程，三条就够把 18 条无关用例打成红。
     */
    private val hosts = mutableListOf<FakeHost>()

    private fun newHost(ctx: Context): FakeHost = FakeHost(ctx).also { hosts.add(it) }

    @After
    fun tearDown() {
        hosts.forEach { it.fileExecutor.shutdownNow() }
        hosts.clear()
    }

    private fun collectTexts(view: View, out: MutableList<TextView>) {
        if (view is TextView) out.add(view)
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) collectTexts(view.getChildAt(i), out)
        }
    }

    private fun noteWith(sheet: View, text: String): TextView? {
        val all = mutableListOf<TextView>()
        collectTexts(sheet, all)
        return all.firstOrNull { it.text.toString() == text }
    }

    /**
     * 面板还没建就写下的状态行，必须在面板建好时补画出来。
     *
     * 这是真机上 100% 发生的那条顺序：公告与拨号结果都早于用户第一次点开文件面板。
     */
    @Test
    fun statusWrittenBeforeThePanelExistsIsPaintedWhenThePanelIsBuilt() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = FilePaneController(newHost(context), context, onOpenManager = { }, onPasteRemote = { })

        // 面板还不存在 —— 这一步以前是静默丢弃。
        pane.renderFileChannel(CONNECTED)

        val sheet = pane.buildSheet()

        val note = noteWith(sheet, CONNECTED)
        assertNotNull("面板建好之前写下的状态行必须在面板建好时补画，否则用户永远看不出走的是哪条连接", note)
        assertEquals("补画出来的状态行必须是可见的", View.VISIBLE, note!!.visibility)
    }

    /** 面板建好之后再写：立刻可见。 */
    @Test
    fun statusWrittenAfterThePanelExistsIsVisibleImmediately() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = FilePaneController(newHost(context), context, onOpenManager = { }, onPasteRemote = { })
        val sheet = pane.buildSheet()

        pane.renderFileChannel(FALLBACK)

        val note = noteWith(sheet, FALLBACK)
        assertNotNull("面板已存在时状态行必须当场写进去", note)
        assertEquals(View.VISIBLE, note!!.visibility)
    }

    /** 空文本 = 收起那一行（没有状态可报时不该留一条空白占位）。 */
    @Test
    fun emptyStatusHidesTheLine() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = FilePaneController(newHost(context), context, onOpenManager = { }, onPasteRemote = { })
        val sheet = pane.buildSheet()

        pane.renderFileChannel(CONNECTED)
        // 先抓住那行控件：清空之后它的文本就变了，按文本再找会找不到。
        val note = noteWith(sheet, CONNECTED)
        assertNotNull("先得能画出来，才谈得上收起", note)
        assertEquals(View.VISIBLE, note!!.visibility)

        pane.renderFileChannel("")

        assertEquals("清空之后那一行必须收起", View.GONE, note.visibility)
    }
}
