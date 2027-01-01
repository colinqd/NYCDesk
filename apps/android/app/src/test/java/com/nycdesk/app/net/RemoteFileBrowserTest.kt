package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileBrowseMsg
import com.nycdesk.app.support.RecordingFileTransport
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class RemoteFileBrowserTest {

    @Test
    fun `next page appends rather than replacing the first page`() {
        val transport = RecordingFileTransport()
        val browser = RemoteFileBrowser(transport)
        browser.start()
        assertTrue(browser.current.loading)
        assertEquals(1, transport.controls.size)

        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = ".",
                root = "用户目录",
                entries = listOf(FileBrowseMsg.Entry("a.txt", 1L, false)),
                nextPageToken = "page-2",
                errorCode = "",
                message = "",
            ),
        ))
        assertEquals(listOf("a.txt"), browser.current.entries.map { it.name })
        assertTrue(browser.current.hasMore)

        browser.loadMore()
        assertTrue(browser.current.loading)
        assertEquals(2, transport.controls.size)
        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = ".",
                root = "用户目录",
                entries = listOf(
                    FileBrowseMsg.Entry("b.txt", 2L, false),
                    FileBrowseMsg.Entry("a.txt", 1L, false),
                ),
                nextPageToken = "",
                errorCode = "",
                message = "",
            ),
        ))

        assertFalse(browser.current.loading)
        assertFalse(browser.current.hasMore)
        assertEquals(listOf("a.txt", "b.txt"), browser.current.entries.map { it.name })
    }

    @Test
    fun `整机根：盘符条目可进入，上一级回到盘符列表`() {
        val transport = RecordingFileTransport()
        val browser = RemoteFileBrowser(transport)
        browser.start()
        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = ".",
                root = "",
                entries = listOf(
                    FileBrowseMsg.Entry("C:", 0L, true),
                    FileBrowseMsg.Entry("D:", 0L, true),
                ),
                nextPageToken = "",
                errorCode = "",
                message = "",
            ),
        ))
        assertEquals(listOf("C:", "D:"), browser.current.entries.map { it.name })
        assertEquals(".", browser.current.path)

        browser.enter("C:")
        assertEquals("C:", browser.current.path)
        assertTrue(browser.current.entries.isEmpty())
        val request = transport.controls.last()
        assertTrue("进入盘符要发相对路径 C:：$request", request.contains("\"path\":\"C:\""))

        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = "C:",
                root = "",
                entries = listOf(FileBrowseMsg.Entry("Users", 0L, true)),
                nextPageToken = "",
                errorCode = "",
                message = "",
            ),
        ))
        assertEquals(listOf("Users"), browser.current.entries.map { it.name })
        assertFalse(browser.current.atRoot)

        browser.up()
        assertEquals(".", browser.current.path)
        assertTrue(browser.current.atRoot)
        assertTrue(transport.controls.last().contains("\"path\":\".\""))
    }

    @Test
    fun `refresh does not overlap a request already in flight`() {
        val transport = RecordingFileTransport()
        val browser = RemoteFileBrowser(transport)

        browser.start()
        assertEquals(1, transport.controls.size)
        assertTrue(browser.current.loading)

        browser.refresh()
        assertEquals("same-directory refresh is ignored while the first page is pending", 1, transport.controls.size)

        browser.onMessage(
            FileBrowseMsg.Inbound.List(
                FileBrowseMsg.ListReply(
                    path = ".",
                    root = "用户目录",
                    entries = listOf(FileBrowseMsg.Entry("a.txt", 1L, false)),
                    nextPageToken = "",
                    errorCode = "",
                    message = "",
                ),
            ),
        )
        assertFalse(browser.current.loading)

        browser.refresh()
        assertEquals(2, transport.controls.size)
        assertTrue(browser.current.loading)
    }

    @Test
    fun `a late reply from the previous directory is ignored`() {
        val browser = RemoteFileBrowser(RecordingFileTransport())
        browser.start()
        browser.enter("docs")

        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = ".",
                root = "用户目录",
                entries = listOf(FileBrowseMsg.Entry("stale.txt", 1L, false)),
                nextPageToken = "",
                errorCode = "",
                message = "",
            ),
        ))
        assertEquals("docs", browser.current.path)
        assertTrue(browser.current.entries.isEmpty())
        assertTrue(browser.current.loading)

        browser.onMessage(FileBrowseMsg.Inbound.List(
            FileBrowseMsg.ListReply(
                path = "docs",
                root = "用户目录",
                entries = listOf(FileBrowseMsg.Entry("current.txt", 2L, false)),
                nextPageToken = "",
                errorCode = "",
                message = "",
            ),
        ))
        assertEquals(listOf("current.txt"), browser.current.entries.map { it.name })
        assertFalse(browser.current.loading)
    }
}
