package com.nycdesk.app.support

import com.nycdesk.app.net.FileTransport

/**
 * 只记录「发出去的控制帧」的 FileTransport 替身。
 *
 * 为什么抽出来：`RemoteFileBrowserTest` 与 `FmRemoteOperationsTest` 各写了一份逐字相同的五个
 * override。每加一个 FileTransport 方法就要改两处，而漏一处的表现取决于方法有没有默认实现
 * —— 有默认实现时就悄悄走默认，用例照绿。
 */
class RecordingFileTransport : FileTransport {
    val controls = mutableListOf<String>()

    /** 控制帧是否「发得出去」：默认 true；要验失败路径的用例自己置 false。 */
    var accept = true

    override fun sendControl(json: String): Boolean {
        controls += json
        return accept
    }

    override fun sendBulk(json: String): Boolean = true
    override fun inputPending(): Boolean = false
    override fun linkBytesPerSecond(): Long = 0L
}
