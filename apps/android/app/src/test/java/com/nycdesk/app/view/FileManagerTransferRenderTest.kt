package com.nycdesk.app.view

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.view.View
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.files.FilePaneController
import com.nycdesk.app.files.FilePaneHost
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.net.FileTransferController
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.IncomingOffer
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode
import java.io.File
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/**
 * 文件管理页 + 「传输」区在浅色页面上的真像素渲染（NYCD-494）。
 *
 * 为什么要有它：第一版把旧浮层的深色配色原样搬进浅色文件页，标题与按钮在真机上几乎看不见
 * （2026-12-31 实测截图）。`@GraphicsMode(NATIVE)` 用真的 Skia 画出 PNG，肉眼可查、也能断言
 * 画布上确实有非底色像素；图落在 `app/build/renders/NYCD-494/02-file-manager-transfer-section.png`。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@LooperMode(LooperMode.Mode.PAUSED)
class FileManagerTransferRenderTest {

    private class FakeHost(private val density: Float) : FilePaneHost {
        override val fileExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
            Thread(r, "fm-render-test-executor").apply { isDaemon = true }
        }
        override fun dp(value: Int): Int = (value * density).toInt()
        override fun postUi(block: () -> Unit) = block()
        override fun startPickFile(intent: Intent, requestCode: Int) = Unit
        override fun transferController(): FileTransferController? = null
        override fun fileRejection(detail: String) = Unit
        override fun onFilePaneUpdated() = Unit
    }

    @Test
    fun renderFileManagerPageWithTransferContent() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val density = context.resources.displayMetrics.density
        val host = FakeHost(density)
        try {
            val ui = Ui(context)
            val pane = FilePaneController(host, context, onOpenManager = { }, onPasteRemote = { })
            pane.renderFileChannel("文件通道已连接（文件不再占用画面链路）")
            pane.renderClipboardStatus("远端剪贴板：文本 22 字节")
            pane.render(
                FileTransferSnapshot(
                    rows = listOf(
                        TransferRow(
                            id = "t1",
                            name = "报告.pdf",
                            totalBytes = 12L * 1024 * 1024,
                            sentBytes = 4L * 1024 * 1024,
                            stage = TransferStage.SENDING,
                            rateBytesPerSecond = 512L * 1024,
                            etaMs = 16_000,
                        ),
                    ),
                    offers = listOf(IncomingOffer("o1", "合同.docx", 2048, ByteArray(32), 0)),
                ),
            )
            val page = FileManagerView(
                context = context,
                ui = ui,
                store = LocalFileStore(),
                roots = listOf(FmRoot("整机存储", File("/storage/emulated/0"))),
                remote = null,
                onStorageAccess = {},
                transferView = pane.transferSection(),
                onSendFile = {},
                onClose = {},
            )
            val w = (360 * density).toInt()
            val h = (640 * density).toInt()
            page.measure(
                View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY),
            )
            page.layout(0, 0, w, h)
            val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bitmap)
            canvas.drawColor(Color.WHITE)
            page.draw(canvas)

            val nonWhite = countNonWhite(bitmap, w, h)
            assertTrue("文件页没画到画布上（非白像素 $nonWhite）", nonWhite > 2000)

            val out = File("build/renders/NYCD-494")
            out.mkdirs()
            val file = File(out, "02-file-manager-transfer-section.png")
            file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
            assertTrue("PNG 太小，可能是空图：" + file, file.length() > 8_000)
            println("render " + file.name + " bytes=" + file.length() + " nonWhite=" + nonWhite)
        } finally {
            host.fileExecutor.shutdownNow()
        }
    }

    private fun countNonWhite(bitmap: Bitmap, w: Int, h: Int): Int {
        var nonWhite = 0
        for (y in 0 until h step 4) {
            for (x in 0 until w step 4) {
                if (bitmap.getPixel(x, y) != Color.WHITE) nonWhite++
            }
        }
        return nonWhite
    }
}
