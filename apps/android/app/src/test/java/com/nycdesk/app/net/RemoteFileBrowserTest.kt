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
