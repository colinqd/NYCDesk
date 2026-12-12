package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileBrowseMsg

/**
 * 文件管理器（schema_rev 30）的错误码 → 用户能照着做的那一句话。
 *
 * 为什么与 [FileTransferText] 分开：那六条（file_reject 的五个原因 + 发送失败）描述的是
 * **一次已成形的传输**被拒；这六条描述的是"还没开始"（列不出来 / 取不到 / 落不了）。
 * 混在一张表里，改一处就会顺手改到另一处，而两边用户的下一步动作根本不同。
 *
 * 每条都必须回答「发生了什么」+「下一步做什么」。只写"失败"等于没写 —— 用户唯一能做的
 * 就是再点一次，而只有 FILE_BUSY 那一档再点是会有用的。
 */
object FileBrowseText {
    fun problem(errorCode: String, message: String): String = when (errorCode) {
        FileBrowseMsg.ERR_DENIED ->
            "被控端没有开启文件通道（在电脑上带 --allow-file-transfer 重启被控端后再试）"
        FileBrowseMsg.ERR_NOT_FOUND ->
            "这个位置不在了（可能已被移动或删除），点「刷新」重新列一次"
        FileBrowseMsg.ERR_ACCESS_DENIED ->
            "这个位置在被控端允许的目录之外，或电脑上的当前用户没有权限"
        FileBrowseMsg.ERR_IS_DIRECTORY ->
            "这是一份目录，不是文件；点它进入目录，而不是下载"
        FileBrowseMsg.ERR_NOT_DIRECTORY ->
            "这个位置已经不是目录了（可能被替换），点「刷新」重新列一次"
        FileBrowseMsg.ERR_BUSY ->
            "对面正在传另一份文件，等这一份结束再试"
        else -> {
            val head = if (message.isBlank()) "操作失败" else message
            if (errorCode.isEmpty()) head else "$head（$errorCode）"
        }
    }

    /** 列表里的一条：目录只说"目录"（目录大小没有跨平台语义，报数字只会让人误会）。 */
    fun entrySubtitle(entry: RemoteEntry): String =
        if (entry.isDir) "目录" else FileTransferText.bytes(entry.size)

    /**
     * 面板顶部的"当前在哪"。根目录只显示根的绝对路径（用户要知道这是那台电脑上的哪儿）；
     * 子目录再拼上相对路径。
     */
    fun location(root: String, path: String): String {
        val base = root.trimEnd('/', '\\')
        if (path.isEmpty() || path == FileBrowseMsg.ROOT_PATH) {
            return base.ifBlank { FileBrowseMsg.ROOT_PATH }
        }
        if (base.isBlank()) return path
        return "$base/$path"
    }
}
