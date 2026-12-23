package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** 文件管理写操作（schema_rev 31，NYCD-264）：请求字段与应答判别。 */
class FileOpsMsgTest {
    @Test
    fun deleteRequestAlwaysMarksPermanent() {
        val root = Json.parse(FileOpsMsg.deleteRequest("docs", recursive = true)) as Map<*, *>
        assertEquals("docs", root["path"])
        assertEquals(true, root["recursive"])
        // 宿主这一版直接删、不进回收站：请求与应答都必须说清，界面不能写成"移到回收站"。
        assertEquals(true, root["permanent"])
        assertEquals(false, root["reply"])
    }

    @Test
    fun copyRequestCarriesPolicyAndSources() {
        val root = Json.parse(
            FileOpsMsg.copyRequest(
                copyId = "c1",
                sources = listOf("a.txt", "dir"),
                destDir = "backup",
                recursive = true,
                conflict = FileOpsMsg.Conflict.OVERWRITE,
            ),
        ) as Map<*, *>
        assertEquals("c1", root["copy_id"])
        assertEquals("Overwrite", root["conflict"])
        assertEquals(listOf("a.txt", "dir"), root["sources"])
        assertEquals(true, root["recursive"])
    }

    @Test
    fun parseMkdirReply() {
        val inbound = FileOpsMsg.parse(
            """{"path":"d","parents":true,"reply":true,"ok":false,
               "error_code":"FILE_EXISTS","message":"exists"}""",
        )
        assertTrue(inbound is FileOpsMsg.Inbound.Mkdir)
        val reply = (inbound as FileOpsMsg.Inbound.Mkdir).reply
        assertFalse(reply.ok)
        assertEquals("FILE_EXISTS", reply.errorCode)
    }

    @Test
    fun parseDeleteReplyKeepsPermanentAndCounts() {
        val inbound = FileOpsMsg.parse(
            """{"path":"d","recursive":true,"permanent":true,"reply":true,"ok":true,
               "entries_removed":3,"bytes_freed":9}""",
        )
        assertTrue(inbound is FileOpsMsg.Inbound.Delete)
        val reply = (inbound as FileOpsMsg.Inbound.Delete).reply
        assertTrue(reply.ok)
        assertTrue(reply.permanent)
        assertEquals(3, reply.entriesRemoved)
        assertEquals(9L, reply.bytesFreed)
    }

    @Test
    fun parseRenameReplyDoesNotBecomeListReply() {
        // path+name 是改名；这条断言防止判据退化成"带 path 就是列目录"。
        val inbound = FileOpsMsg.parse(
            """{"path":"old","name":"new","reply":true,"ok":true,"new_path":"new"}""",
        )
        assertTrue(inbound is FileOpsMsg.Inbound.Rename)
        assertEquals("new", (inbound as FileOpsMsg.Inbound.Rename).reply.newPath)
    }

    @Test
    fun parseStatReplyKeepsOrderAndMissing() {
        val inbound = FileOpsMsg.parse(
            """{"reply":true,"ok":true,"stats":[
                 {"path":"a","exists":true,"is_dir":false,"size":5,"mtime_ms":7},
                 {"path":"b","exists":false,"is_dir":false,"size":0,"mtime_ms":0,
                  "error_code":"FILE_NOT_FOUND"}]}""",
        )
        assertTrue(inbound is FileOpsMsg.Inbound.Stat)
        val reply = (inbound as FileOpsMsg.Inbound.Stat).reply
        assertEquals(2, reply.stats.size)
        assertEquals("a", reply.stats[0].path)
        assertFalse(reply.stats[1].exists)
        assertEquals("FILE_NOT_FOUND", reply.stats[1].errorCode)
    }

    @Test
    fun parseCopyProgressThenDone() {
        val progress = FileOpsMsg.parse(
            """{"copy_id":"c1","entries_done":3,"entries_total":10,"bytes_done":30,
               "bytes_total":100,"current":"a/b.txt","failed":0}""",
        )
        assertTrue(progress is FileOpsMsg.Inbound.CopyProgressReport)
        assertEquals(3, (progress as FileOpsMsg.Inbound.CopyProgressReport).progress.entriesDone)

        val done = FileOpsMsg.parse(
            """{"copy_id":"c1","ok":false,"partial":true,"entries_done":10,
               "entries_total":10,"bytes_done":90,"bytes_total":100,
               "failures":[{"path":"a/b.txt","error_code":"FILE_ACCESS_DENIED","message":"x"}]}""",
        )
        assertTrue(done is FileOpsMsg.Inbound.CopyFinished)
        val report = (done as FileOpsMsg.Inbound.CopyFinished).done
        assertTrue(report.partial)
        assertFalse(report.ok)
        assertEquals("a/b.txt", report.failures.single().path)
    }

    @Test
    fun parseCopyDoneWithEmptyFailuresIsSuccess() {
        val done = FileOpsMsg.parse(
            """{"copy_id":"c1","ok":true,"partial":false,"entries_done":0,
               "entries_total":0,"bytes_done":0,"bytes_total":0,"failures":[]}""",
        )
        assertTrue(done is FileOpsMsg.Inbound.CopyFinished)
        val report = (done as FileOpsMsg.Inbound.CopyFinished).done
        assertTrue(report.ok)
        assertTrue(report.failures.isEmpty())
    }

    @Test
    fun moveReplyWithoutModeStillParses() {
        val inbound = FileOpsMsg.parse("""{"from":"a","to":"b","reply":true,"ok":true}""")
        assertTrue(inbound is FileOpsMsg.Inbound.Move)
        assertEquals("", (inbound as FileOpsMsg.Inbound.Move).reply.mode)
    }

    @Test
    fun parseRejectsTransferFamilyAndRequests() {
        // 文件族带 transfer_id：不能被读成本族（file_offer 也带 name）。
        assertNull(FileOpsMsg.parse("""{"transfer_id":"t","name":"a","reply":true}"""))
        // 请求方向不是应答：手机上只收应答。
        assertNull(FileOpsMsg.parse("""{"path":"d","parents":true,"reply":false}"""))
        assertNull(FileOpsMsg.parse("not json"))
    }
}
