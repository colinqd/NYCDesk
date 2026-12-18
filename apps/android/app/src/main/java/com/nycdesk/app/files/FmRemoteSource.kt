package com.nycdesk.app.files

/** 文件管理 UI 与会话适配器之间的窄接口；不暴露具体 wire 消息或 Android View。 */
interface FmRemoteSource {
    fun snapshot(): FmRemoteSnapshot
    fun start()
    fun enter(name: String)
    fun up()
    fun refresh()
    fun loadMore() {}

    val opsAvailable: Boolean get() = false
    val opsReason: String get() = "当前没有可用的远端文件操作通道"

    /**
     * 远端路径空间里「[dir] 目录下的 [name]」：与浏览同一套口径（根相对，`.` = 根），
     * 界面拼操作目标用，不自己拼 `/`。
     */
    fun pathFor(dir: String, name: String): String = name

    fun mutate(mutation: FmRemoteMutation, callback: (String?) -> Unit) = callback(opsReason)
    fun download(path: String): Boolean = false
    fun pickUpload(targetDir: String) {}
}
