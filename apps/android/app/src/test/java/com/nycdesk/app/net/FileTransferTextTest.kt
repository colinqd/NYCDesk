package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileRejectReason
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「状态 → 用户看到的那句话」（COL-98：失败不许显示成成功，被拒不许折叠成失败）。
 *
 * 面板上的一行只有三句话：进度、状态、原因。这三句错了，功能"能用"也没人敢用 ——
 * 用户不知道自己传没传成、该不该再点一次。
 */
class FileTransferTextTest {

    private fun row(stage: TransferStage, detail: String = "") = TransferRow(
        id = "t",
        name = "a.bin",
        totalBytes = 1000,
        sentBytes = 500,
        stage = stage,
        detail = detail,
    )

    @Test
    fun `只有 DONE 那一档说成功`() {
        val done = FileTransferText.status(row(TransferStage.DONE))
        assertTrue("成功文案要说明是对方校验通过：$done", done.contains("对方校验通过"))
        for (stage in TransferStage.entries - TransferStage.DONE) {
            val text = FileTransferText.status(row(stage, detail = "原因"))
            assertNotEquals("$stage 不许显示成成功", done, text)
            assertFalse("$stage 的文案里不许出现「已完成」：$text", text.contains("已完成"))
        }
    }

    @Test
    fun `等待校验与传输中是两句话`() {
        val verifying = FileTransferText.status(row(TransferStage.VERIFYING))
        val sending = FileTransferText.status(row(TransferStage.SENDING))
        assertNotEquals(verifying, sending)
        assertTrue("verifying 必须说清还在等什么：$verifying", verifying.contains("校验"))
    }

    @Test
    fun `失败行带着具体原因，不会只剩一句失败`() {
        val text = FileTransferText.status(
            row(TransferStage.FAILED, detail = FileTransferText.rejectReason(FileRejectReason.NoSpace)),
        )
        assertTrue(text.startsWith("失败"))
        assertTrue("原因必须出现在这一行里：$text", text.contains("磁盘空间"))
    }

    @Test
    fun `五种拒绝原因两两不同且各自指明下一步`() {
        val texts = FileRejectReason.entries.map { FileTransferText.rejectReason(it) }
        assertEquals(texts.size, texts.toSet().size)
        for (i in texts.indices) {
            for (j in i + 1 until texts.size) {
                assertNotEquals(texts[i], texts[j])
            }
        }
        assertTrue(texts.all { it.length > 8 })
    }

    @Test
    fun `进度行拿不到速率时不写速率与剩余时间`() {
        val noRate = FileTransferText.progress(0, 1000, 0, 0)
        assertEquals("0 B / 1000 B", noRate)
        val withRate = FileTransferText.progress(2_097_152, 4_194_304, 1_048_576, 2_000)
        assertTrue(withRate.contains("2.0 MB / 4.0 MB"))
        assertTrue(withRate.contains("1.0 MB/s"))
        assertTrue(withRate.contains("剩余"))
    }

    @Test
    fun `字节数与时长按人话格式化`() {
        assertEquals("0 B", FileTransferText.bytes(0))
        assertEquals("999 B", FileTransferText.bytes(999))
        assertEquals("1.0 KB", FileTransferText.bytes(1024))
        assertEquals("100.0 MB", FileTransferText.bytes(100L * 1024 * 1024))
        assertEquals("1.0 GB", FileTransferText.bytes(1024L * 1024 * 1024))
        assertEquals("3 秒", FileTransferText.duration(2_400))
        assertEquals("2 分钟", FileTransferText.duration(90_000))
    }

    @Test
    fun `入口文案随传输数量变化，且不再带 emoji`() {
        assertEquals("文件", FileTransferText.entryLabel(0))
        assertEquals("文件 · 2", FileTransferText.entryLabel(2))
        assertNotEquals(FileTransferText.entryLabel(0), FileTransferText.entryLabel(1))
        // 图标由底栏的 vector drawable 画（NYCD-142）：文案里再带一个 emoji 就是同一个意思画两遍，
        // 而且 emoji 的字宽在不同 ROM 上不一样，会让底栏那枚槽位忽宽忽窄。
        val label = FileTransferText.entryLabel(2)
        val emoji = label.any { it.code in 0x1F300..0x1FAFF || it.code in 0x2600..0x27BF }
        assertFalse("文案里不许再有 emoji：$label", emoji)
    }

    @Test
    fun `接收要约把文件名与大小都摆出来`() {
        val text = FileTransferText.offer("报告.pdf", 12L * 1024 * 1024)
        assertTrue(text.contains("报告.pdf"))
        assertTrue(text.contains("12.0 MB"))
    }
}
