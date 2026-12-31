package com.nycdesk.app.view

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.R
import com.nycdesk.app.files.FilePaneController
import com.nycdesk.app.files.FilePaneHost
import com.nycdesk.app.net.FileTransferController
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.IncomingOffer
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import com.nycdesk.app.support.RecordingFileTransport
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/**
 * 文件管理页「传输」区上的两行状态（文件通道 / 远端剪贴板）与传输行（2026-12-22 真机 P0；NYCD-494 并入文件页）。
 *
 * 现场形态：`channelNote` 原来在面板**第一次被打开时**才建，而公告与拨号结果都在会话开始
 * 那一刻就定了 —— 那时控件还不存在。原来的 `renderFileChannel` 开头就是
 * `val note = channelNote ?: return`，于是这行字**永远**写不进去：真机上打开文件面板，
 * 既没有「已连接」也没有「已退回会话通道」，用户完全看不出文件走的是哪条连接。
 *
 * 2026-12-31（NYCD-494）：浮层并入文件管理页的「传输」区 —— 控件建得更晚了（页面第一次打开时），
 * 所以「先写文本、建区时补画」这条更要钉住；同时旧浮层两行状态共用一个 TextView、后写盖先写，
 * 现在必须是两个独立控件。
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
        const val CLIPBOARD = "远端剪贴板：文本 22 字节"
        const val PASTE_LABEL = "粘贴远端剪贴板"
    }

    private class FakeHost(private val ctx: Context) : FilePaneHost {
        override val fileExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
            Thread(r, "file-pane-test-executor").apply { isDaemon = true }
        }
        var controller: FileTransferController? = null
        override fun dp(value: Int): Int = value
        override fun postUi(block: () -> Unit) = block()
        override fun startPickFile(intent: Intent, requestCode: Int) = Unit
        override fun transferController(): FileTransferController? = controller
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

    private fun noteWith(section: View, text: String): TextView? {
        val all = mutableListOf<TextView>()
        collectTexts(section, all)
        return all.firstOrNull { it.text.toString() == text }
    }

    private fun newPane(
        context: Context,
        onOpenManager: () -> Unit = {},
        onPasteRemote: () -> Unit = {},
    ): FilePaneController =
        FilePaneController(newHost(context), context, onOpenManager = onOpenManager, onPasteRemote = onPasteRemote)

    /**
     * 传输区还没建就写下的状态行，必须在传输区建好时补画出来。
     *
     * 这是真机上 100% 发生的那条顺序：公告与拨号结果都早于用户第一次打开文件管理页。
     */
    @Test
    fun statusWrittenBeforeTheSectionExistsIsPaintedWhenTheSectionIsBuilt() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)

        // 传输区还不存在 —— 这一步以前是静默丢弃。
        pane.renderFileChannel(CONNECTED)

        val section = pane.transferSection()

        val note = noteWith(section, CONNECTED)
        assertNotNull("传输区建好之前写下的状态行必须在建好时补画，否则用户永远看不出走的是哪条连接", note)
        assertEquals("补画出来的状态行必须是可见的", View.VISIBLE, note!!.visibility)
    }

    /** 传输区建好之后再写：立刻可见。 */
    @Test
    fun statusWrittenAfterTheSectionExistsIsVisibleImmediately() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        val section = pane.transferSection()

        pane.renderFileChannel(FALLBACK)

        val note = noteWith(section, FALLBACK)
        assertNotNull("传输区已存在时状态行必须当场写进去", note)
        assertEquals(View.VISIBLE, note!!.visibility)
    }

    /** 空文本 = 收起那一行（没有状态可报时不该留一条空白占位）。 */
    @Test
    fun emptyStatusHidesTheLine() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        val section = pane.transferSection()

        pane.renderFileChannel(CONNECTED)
        // 先抓住那行控件：清空之后它的文本就变了，按文本再找会找不到。
        val note = noteWith(section, CONNECTED)
        assertNotNull("先得能画出来，才谈得上收起", note)
        assertEquals(View.VISIBLE, note!!.visibility)

        pane.renderFileChannel("")

        assertEquals("清空之后那一行必须收起", View.GONE, note.visibility)
    }

    /**
     * 文件通道状态与远端剪贴板状态是**两行独立控件**：后写的不能把先写的盖掉。
     *
     * 旧浮层两行共用一个 TextView，后写覆盖先写 —— 「文件通道走哪条路」和「远端剪贴板
     * 有什么」永远只能看见一条。并入文件管理页时拆成两个控件，这里用真控件钉住。
     */
    @Test
    fun clipboardStatusAndFileChannelStatusAreIndependentLines() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        pane.renderFileChannel(CONNECTED)
        pane.renderClipboardStatus(CLIPBOARD)
        val section = pane.transferSection()

        val channel = noteWith(section, CONNECTED)
        val clip = noteWith(section, CLIPBOARD)
        assertNotNull("文件通道状态行必须可见", channel)
        assertNotNull("剪贴板状态行必须可见（不许被文件通道状态覆盖）", clip)
        assertNotSame("两行状态必须是两个独立控件", channel, clip)
        assertEquals(View.VISIBLE, channel!!.visibility)
        assertEquals(View.VISIBLE, clip!!.visibility)

        // 再写文件通道状态：剪贴板那一行原样保留。
        pane.renderFileChannel(FALLBACK)
        assertEquals(FALLBACK, channel.text.toString())
        assertEquals(CLIPBOARD, clip.text.toString())

        // 反过来：剪贴板先清空，不影响文件通道状态。
        pane.renderClipboardStatus("")
        assertEquals(View.GONE, clip.visibility)
        assertEquals(View.VISIBLE, channel.visibility)
        assertEquals(FALLBACK, channel.text.toString())
    }

    /** 传输快照在传输区建好之前就到了：建区时补画传输行（发送进度就画在这里）。 */
    @Test
    fun transferRowsArrivedBeforeTheSectionExistsArePaintedWhenTheSectionIsBuilt() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        pane.render(
            FileTransferSnapshot(
                rows = listOf(TransferRow("t1", "报告.pdf", totalBytes = 100, sentBytes = 40, stage = TransferStage.SENDING)),
            ),
        )

        val section = pane.transferSection()

        assertNotNull("建区时要把已到的传输行补画出来（发送进度就画在这里）", noteWith(section, "报告.pdf"))
        assertNotNull("进行中的独立通道传输要有暂停按钮", noteWith(section, "暂停"))
        assertNotNull("进行中的传输要有取消发送按钮", noteWith(section, "取消发送"))
    }

    /** 收到的文件要约要画在传输区里，带「接收」「拒绝」两个显式按钮。 */
    @Test
    fun incomingOfferIsPaintedWithAcceptAndRejectButtons() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        val section = pane.transferSection()
        pane.render(
            FileTransferSnapshot(
                offers = listOf(IncomingOffer("o1", "合同.docx", 2048, ByteArray(32), 0)),
            ),
        )

        assertNotNull("要约要写清谁想发来什么、多大", noteWith(section, "对方想发来 合同.docx（2.0 KB）"))
        assertNotNull("要约要有「接收」按钮", noteWith(section, "接收"))
        assertNotNull("要约要有「拒绝」按钮", noteWith(section, "拒绝"))
    }

    /** 「粘贴远端剪贴板」按钮真的接在 onPasteRemote 上（不是空 onClick）。 */
    @Test
    fun pasteRemoteClipboardButtonCallsTheHost() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        var pasted = 0
        val pane = newPane(context, onPasteRemote = { pasted += 1 })
        val section = pane.transferSection()

        val button = noteWith(section, PASTE_LABEL)
        assertNotNull("传输区必须有粘贴远端剪贴板入口", button)
        button!!.performClick()

        assertEquals("点粘贴按钮必须真的走 onPasteRemote", 1, pasted)
    }

    /** SAF 返回后不再打开浮层：startSend 先把文件管理页摆出来（进度画在页内传输区）。 */
    @Test
    fun startSendOpensTheFileManagerPageInsteadOfARemovedSheet() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val host = newHost(context)
        host.controller = FileTransferController(RecordingFileTransport())
        var opened = 0
        val pane = FilePaneController(host, context, onOpenManager = { opened += 1 }, onPasteRemote = { })

        pane.startSend(Uri.parse("content://com.example.test/none"))

        assertEquals("SAF 选完文件必须保证文件管理页打开（不再开画面页浮层）", 1, opened)
    }

    /**
     * 传输区在浅色文件管理页上必须用页面令牌（colors.xml），不能沿用深色浮层的浅字/深底砖。
     *
     * 2026-12-31 真机第一版实测：标题「传输」(#E6EDF3) 与 barButton 在 #F0F2F5 页面底上几乎看不见 ——
     * 旧浮层是压在远端画面上的深色面板，并入浅色文件页后整块要换成页面色。
     */
    @Test
    fun transferSectionUsesLightPageColorsNotOverlayColors() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        val section = pane.transferSection()

        val title = noteWith(section, "传输")
        assertNotNull("传输区必须有标题", title)
        assertEquals(
            "标题必须用页面文字色（不是浮层浅字）",
            context.getColor(R.color.nyc_text),
            title!!.currentTextColor,
        )
        val paste = noteWith(section, PASTE_LABEL)
        assertNotNull("传输区必须有粘贴入口", paste)
        assertEquals(
            "粘贴按钮必须用页面主色（不是浮层深底白字）",
            context.getColor(R.color.nyc_primary),
            paste!!.currentTextColor,
        )
        assertNull("粘贴按钮不许再套浮层的深色砖背景", paste.background)
    }

    /** 每次打开文件管理页都会新建页面宿主：取回传输区时必须先从旧宿主摘下，否则挂进新宿主会崩。 */
    @Test
    fun sectionCanBeMovedToANewPageHost() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val pane = newPane(context)
        val first = pane.transferSection()
        val oldHost = LinearLayout(context).apply { addView(first) }
        assertEquals(1, oldHost.childCount)

        val again = pane.transferSection()

        assertEquals("每次打开文件管理页拿到的是同一个传输区", first, again)
        assertNull("取回时必须先从旧页面摘下，否则挂进新页面会崩", again.parent)
        val newHost = LinearLayout(context).apply { addView(again) }
        assertEquals(1, newHost.childCount)
    }
}
