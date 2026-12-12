package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileBrowseMsg

/** 远端目录里的一条（界面一行）。 */
data class RemoteEntry(val name: String, val size: Long, val isDir: Boolean)

/**
 * 远端目录面板的状态。**不可变**：每次变化换一个新对象，UI 不会读到半截状态。
 *
 * [errorCode] 与 [errorText] 分开：[errorCode] 是协议给的原因（机器可分支），[errorText] 是
 * 给用户看的那一句（带下一步动作）。界面只在 [errorCode] 非空时显示它 —— 用户明确要求过
 * 「说明文字只在出错时出现」。
 */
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
 * 远端目录浏览器（schema_rev 30，NYCD-234）：发 file_list 请求、收应答、维护"当前在哪"。
 *
 * 为什么与 [FileTransferController] 分开：这两个状态机回答的是不同的问题 ——
 * 一个"远端有什么"，一个"这一份文件传到哪了"。合成一个之后，一次目录刷新会把传输行
 * 重建一遍，而传输的每秒进度不该推动列表重绘（对端只有 200 项一页，重绘是纯浪费）。
 *
 * 线程纪律：请求来自 UI 线程，应答来自会话读线程；[onChanged] 可能在任一线程上，
 * 实现方（UI）自己 post 回主线程。
 */
class RemoteFileBrowser(
    private val transport: FileTransport,
    private val onChanged: (RemoteDirSnapshot) -> Unit = {},
) {
    private val lock = Any()
    private var snapshot = RemoteDirSnapshot()
    private var nextToken = ""

    /** 进入面板时列根。重复调用是安全的（只是再问一次）。 */
    fun start() {
        request(FileBrowseMsg.ROOT_PATH, "")
    }

    /** 重新列当前目录（下拉刷新 / 出错后重试）。 */
    fun refresh() {
        val path = synchronized(lock) { snapshot.path }
        request(path, "")
    }

    /** 点一个目录：它的子项。名字是协议给的基名，拼接只发生在这里。 */
    fun enter(name: String) {
        val path = synchronized(lock) { FileBrowseMsg.childPath(snapshot.path, name) }
        request(path, "")
    }

    /**
     * 返回上级。根再往上还是根：越界由服务端拒（FILE_ACCESS_DENIED），客户端不自己拼 `..`。
     */
    fun up() {
        val path = synchronized(lock) { FileBrowseMsg.parentPath(snapshot.path) }
        request(path, "")
    }

    /** 翻到下一页（服务端给的不透明 token 原样带回去）。 */
    fun loadMore() {
        synchronized(lock) {
            if (snapshot.loading || !snapshot.hasMore) return
            val token = nextToken
            val path = snapshot.path
            requestLocked(path, token)
        }
        notifyChanged()
    }

    /**
     * 会话读线程转来的浏览消息。只认应答（[FileBrowseMsg] 已经在解析时过滤过请求方向）。
     */
    fun onMessage(message: FileBrowseMsg.Inbound) {
        when (message) {
            is FileBrowseMsg.Inbound.List -> applyList(message.reply)
            // 下载失败不在这里显示：那条错误属于"取这个文件"这个动作，归传输面板一行。
            is FileBrowseMsg.Inbound.GetFailed -> Unit
        }
    }

    /** 当前目录页（不可变）。属性而不是函数：它没有副作用，只是把锁里的那份读出来。 */
    val current: RemoteDirSnapshot get() = synchronized(lock) { snapshot }

    private fun request(path: String, token: String) {
        synchronized(lock) { requestLocked(path, token) }
        notifyChanged()
    }

    private fun requestLocked(path: String, token: String) {
        // 立刻把 loading 摆出来：慢链路上"点了没反应"是这一功能最容易被当成坏掉的样子。
        snapshot = snapshot.copy(
            path = path,
            loading = true,
            errorCode = "",
            errorText = "",
        )
        nextToken = token
        transport.sendControl(FileBrowseMsg.listRequest(path, token))
    }

    private fun applyList(reply: FileBrowseMsg.ListReply) {
        synchronized(lock) {
            if (!reply.ok) {
                snapshot = snapshot.copy(
                    loading = false,
                    entries = emptyList(),
                    errorCode = reply.errorCode,
                    errorText = FileBrowseText.problem(reply.errorCode, reply.message),
                    hasMore = false,
                )
                nextToken = ""
            } else {
                snapshot = RemoteDirSnapshot(
                    // 服务端给的是**规范化之后**的路径（"a/../b" → "b"），以它为准。
                    path = reply.path.ifBlank { snapshot.path },
                    root = reply.root.ifBlank { snapshot.root },
                    entries = reply.entries.map { RemoteEntry(it.name, it.size, it.isDir) },
                    loading = false,
                    hasMore = reply.hasMore,
                )
                nextToken = reply.nextPageToken
            }
        }
        notifyChanged()
    }

    private fun notifyChanged() {
        onChanged(current)
    }
}
