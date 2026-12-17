package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileBrowseMsg

/** 远端目录里的一条（界面一行）。 */
data class RemoteEntry(val name: String, val size: Long, val isDir: Boolean)

/** 远端目录面板的状态。 */
data class RemoteDirSnapshot(
    val path: String = FileBrowseMsg.ROOT_PATH,
    val root: String = "",
    val entries: List<RemoteEntry> = emptyList(),
    val loading: Boolean = false,
    val errorCode: String = "",
    val errorText: String = "",
    val hasMore: Boolean = false,
) {
    val atRoot: Boolean get() = path == FileBrowseMsg.ROOT_PATH
}

/**
 * 远端目录浏览器：发 file_list 请求、收应答、维护当前目录与分页。
 *
 * 请求和应答没有通用 request id，因此用 in-flight path/token 丢弃已离开目录后迟到的回复。
 * 下一页必须追加而不是替换已有列表；目录切换/刷新则从第一页重新开始。
 */
class RemoteFileBrowser(
    private val transport: FileTransport,
    private val onChanged: (RemoteDirSnapshot) -> Unit = {},
) {
    private val lock = Any()
    private var snapshot = RemoteDirSnapshot()
    private var nextToken = ""
    private var inFlightPath = ""
    private var inFlightToken = ""

    fun start() = request(FileBrowseMsg.ROOT_PATH, "")

    fun refresh() {
        val path = synchronized(lock) {
            if (snapshot.loading) return
            snapshot.path
        }
        request(path, "")
    }

    fun enter(name: String) {
        val path = synchronized(lock) { FileBrowseMsg.childPath(snapshot.path, name) }
        request(path, "")
    }

    fun up() {
        val path = synchronized(lock) { FileBrowseMsg.parentPath(snapshot.path) }
        request(path, "")
    }

    fun loadMore() {
        synchronized(lock) {
            if (snapshot.loading || !snapshot.hasMore) return
            requestLocked(snapshot.path, nextToken)
        }
        notifyChanged()
    }

    fun onMessage(message: FileBrowseMsg.Inbound) {
        when (message) {
            is FileBrowseMsg.Inbound.List -> applyList(message.reply)
            is FileBrowseMsg.Inbound.GetFailed -> Unit
        }
    }

    val current: RemoteDirSnapshot get() = synchronized(lock) { snapshot }

    private fun request(path: String, token: String) {
        synchronized(lock) { requestLocked(path, token) }
        notifyChanged()
    }

    private fun requestLocked(path: String, token: String) {
        // 同一目录/同一页已经在请求时忽略重复刷新，避免无 request id 的协议出现应答串线。
        if (snapshot.loading && snapshot.path == path && inFlightToken == token) return
        inFlightPath = path
        inFlightToken = token
        val changedDirectory = snapshot.path != path
        snapshot = snapshot.copy(
            path = path,
            entries = if (changedDirectory || token.isEmpty()) emptyList() else snapshot.entries,
            loading = true,
            errorCode = "",
            errorText = "",
            hasMore = if (changedDirectory || token.isEmpty()) false else snapshot.hasMore,
        )
        if (token.isEmpty()) nextToken = ""
        if (!transport.sendControl(FileBrowseMsg.listRequest(path, token))) {
            snapshot = snapshot.copy(
                loading = false,
                errorCode = "FILE_BUSY",
                errorText = "当前会话写通道不可用，暂时无法读取目录",
            )
            inFlightPath = ""
            inFlightToken = ""
        }
    }

    private fun applyList(reply: FileBrowseMsg.ListReply) {
        synchronized(lock) {
            if (inFlightPath.isEmpty() || reply.path != inFlightPath) return
            if (!reply.ok) {
                snapshot = snapshot.copy(
                    loading = false,
                    errorCode = reply.errorCode,
                    errorText = FileBrowseText.problem(reply.errorCode, reply.message),
                    hasMore = false,
                )
                nextToken = ""
            } else {
                val page = reply.entries.map { RemoteEntry(it.name, it.size, it.isDir) }
                val combined = if (inFlightToken.isEmpty()) page else snapshot.entries + page
                snapshot = RemoteDirSnapshot(
                    path = reply.path.ifBlank { snapshot.path },
                    root = reply.root.ifBlank { snapshot.root },
                    entries = combined.distinctBy { it.name },
                    loading = false,
                    hasMore = reply.hasMore,
                )
                nextToken = reply.nextPageToken
            }
            inFlightPath = ""
            inFlightToken = ""
        }
        notifyChanged()
    }

    private fun notifyChanged() {
        onChanged(current)
    }
}
