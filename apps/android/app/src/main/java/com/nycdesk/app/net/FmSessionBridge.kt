package com.nycdesk.app.net

import com.nycdesk.app.files.FmRemoteMutation
import com.nycdesk.app.files.FmRemoteSnapshot
import com.nycdesk.app.files.FmRemoteSource
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.protocol.FileBrowseMsg

/** 将目录浏览、元数据操作与单文件传输组合成文件管理器所需的会话能力。 */
class FmSessionBridge(
    private val browser: RemoteFileBrowser?,
    private val operations: FmRemoteOperations?,
    private val transfers: FileTransferController?,
    private val onPickUpload: (String) -> Unit,
) : FmRemoteSource {
    override fun snapshot(): FmRemoteSnapshot {
        val current = browser?.current
            ?: return FmRemoteSnapshot(available = false, reason = "当前没有会话：先连上被控端再浏览对方文件")
        return FmRemoteSnapshot(
            path = current.path,
            root = current.root,
            entries = current.entries.map { FsEntry(it.name, it.size, it.isDir) },
            loading = current.loading,
            errorText = current.errorText,
            available = true,
            hasMore = current.hasMore,
        )
    }

    override fun start() { browser?.start() }
    override fun enter(name: String) { browser?.enter(name) }
    override fun up() { browser?.up() }
    override fun refresh() { browser?.refresh() }
    override fun loadMore() { browser?.loadMore() }

    override val opsAvailable: Boolean get() = operations != null
    override val opsReason: String
        get() = if (opsAvailable) "" else "当前没有可用会话，请先连接被控端"

    override fun mutate(mutation: FmRemoteMutation, callback: (String?) -> Unit) {
        val target = operations
        if (target == null) {
            callback(opsReason)
            return
        }
        when (mutation) {
            is FmRemoteMutation.MakeDirectory -> target.makeDirectory(mutation.path, callback)
            is FmRemoteMutation.Delete -> target.delete(mutation.path, mutation.recursive, callback)
            is FmRemoteMutation.Rename -> target.rename(mutation.path, mutation.name, callback)
            is FmRemoteMutation.Move -> target.move(mutation.from, mutation.to, callback)
        }
    }

    override fun download(path: String): Boolean {
        val controller = transfers ?: return false
        val name = path.substringAfterLast('/')
        return controller.requestDownload(path, controller.resumeOffsetFor(name))
    }

    override fun pickUpload(targetDir: String) = onPickUpload(targetDir)
}
