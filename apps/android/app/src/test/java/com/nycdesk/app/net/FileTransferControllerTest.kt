package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.FileRejectReason
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.Assert.fail
import java.util.Collections

/**
 * 控制器：把状态机挂到自己的线程上，并把结果推成界面行。
 *
 * 这里钉的是"接线"而不是协议（协议在 [FileSenderTest]）：入站 accept 能推进、文件真传完后
 * 只有对端确认才落到 DONE、对端的接收要约能出现在面板上并被如实拒绝。
 */
class FileTransferControllerTest {

    private class RecordingTransport : FileTransport {
        val control: MutableList<String> = Collections.synchronizedList(mutableListOf())
        val bulk: MutableList<String> = Collections.synchronizedList(mutableListOf())

        override fun sendControl(json: String): Boolean {
            control += json
            return true
        }

        override fun sendBulk(json: String): Boolean {
            bulk += json
            return true
        }

        override fun inputPending(): Boolean = false

        override fun linkBytesPerSecond(): Long = 4L * 1024 * 1024
    }

    @Test
    fun `完整链路——send 之后自动算 sha 发 offer，对端确认后行落到 DONE`() {
        val transport = RecordingTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            val source = MemorySource(size = 1024, name = "f.bin")
            assertTrue(controller.send(source))
            waitUntil("offer 发出去") { transport.control.any { it.contains("\"direction\"") } }
            val offer = Json.parse(transport.control.first { it.contains("\"direction\"") }) as Map<*, *>
            assertEquals("f.bin", offer.str("name"))
            assertEquals(1024L, offer.long("size"))
            assertNotNull("整文件 sha256 必须真的算出来", offer.str("sha256"))
            val id = offer.str("transfer_id")!!

            controller.onFileInbound(FileInbound.Accept(id, 0, 8192))
            waitUntil("块发完并发出 file_done") {
                transport.bulk.any { (Json.parse(it) as Map<*, *>).containsKey("ok") }
            }
            waitUntil("面板上是「等待对方校验」") {
                controller.snapshot().rows.firstOrNull()?.stage == TransferStage.VERIFYING
            }
            assertFalse(
                "对端没确认之前不许出现成功",
                controller.snapshot().rows.any { it.stage == TransferStage.DONE },
            )

            controller.onFileInbound(FileInbound.Accept(id, 1024, 0))
            waitUntil("确认之后落到 DONE") {
                controller.snapshot().rows.any { it.stage == TransferStage.DONE }
            }
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `被拒时面板上留下那一行和具体原因`() {
        val transport = RecordingTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            assertTrue(controller.send(MemorySource(size = 512, name = "f.bin")))
            waitUntil("offer 发出去") { transport.control.isNotEmpty() }
            val id = (Json.parse(transport.control.first()) as Map<*, *>).str("transfer_id")!!
            controller.onFileInbound(FileInbound.Reject(id, FileRejectReason.NoSpace))
            waitUntil("失败那一行留在面板上") {
                controller.snapshot().rows.any { it.stage == TransferStage.FAILED }
            }
            val row = controller.snapshot().rows.first { it.stage == TransferStage.FAILED }
            assertTrue("原因必须写进这一行：${row.detail}", row.detail.contains("磁盘空间"))
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `对端的接收要约出现在面板上，接收在本版如实回 Unsupported`() {
        val transport = RecordingTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            controller.onFileInbound(
                FileInbound.Offer(
                    transferId = "peer-1",
                    direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
                    name = "报告.pdf",
                    size = 2048,
                    sha256 = ByteArray(32),
                    resumeFrom = 0,
                ),
            )
            val offer = controller.snapshot().offers.single()
            assertEquals("报告.pdf", offer.name)

            controller.decideOffer("peer-1", accept = true)
            val reject = Json.parse(transport.control.single()) as Map<*, *>
            assertEquals("peer-1", reject.str("transfer_id"))
            assertEquals(
                "本版没有接收实现：必须如实回 Unsupported，而不是假装接受",
                FileRejectReason.Unsupported.wire,
                reject.str("reason"),
            )
            val row = controller.snapshot().rows.single()
            assertEquals(TransferStage.CANCELLED, row.stage)
            assertTrue(row.detail.contains("Unsupported"))
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `拒绝要约回 Denied，与本机没有接收能力区分开`() {
        val transport = RecordingTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            controller.onFileInbound(
                FileInbound.Offer("peer-2", FileMsg.DIRECTION_HOST_TO_CLIENT, "a.bin", 10, ByteArray(32), 0),
            )
            controller.decideOffer("peer-2", accept = false)
            val reject = Json.parse(transport.control.single()) as Map<*, *>
            assertEquals(FileRejectReason.Denied.wire, reject.str("reason"))
        } finally {
            controller.stop()
        }
    }
}
