package com.nycdesk.app.files

import com.nycdesk.app.protocol.ClipboardMsg

/**
 * 剪贴板状态行的文案（纯函数，可单测）。
 *
 * 为什么单独一个对象而不是写在 [FilePaneController] 里：那段文案有三条分支（空 / 敏感 /
 * 失败），而 `FilePaneController` 已经顶到 detekt 的函数数上限了。抽出来之后它还能被
 * 单测直接钉住 —— 界面文案是用户唯一能看到的"剪贴板到底怎么了"。
 */
object ClipboardStatusText {

    /** 远端公告：只说"有什么"，不说内容。 */
    fun remote(notice: ClipboardMsg.Notice): String {
        if (notice.formats.isEmpty()) return "远端剪贴板：空"
        val what = when {
            notice.formats.contains(ClipboardMsg.Format.PNG) ||
                notice.formats.contains(ClipboardMsg.Format.DIB) ->
                if (notice.imageWidth > 0) {
                    "图片 ${notice.imageWidth}×${notice.imageHeight}"
                } else {
                    "图片"
                }
            notice.formats.contains(ClipboardMsg.Format.FILES) -> "${notice.fileCount} 个文件"
            else -> "文本 ${notice.textBytes} 字节"
        }
        // 敏感内容必须显式标出：静默同步一份密码是本功能最坏的一种错法。
        val suffix = if (notice.sensitive) "（敏感内容，需手动确认）" else ""
        return "远端剪贴板：$what$suffix"
    }

    /** 拉到的内容：如实报告结果。 */
    fun arrived(data: ClipboardMsg.Data): String = when {
        data.errorCode.isNotEmpty() -> "剪贴板：${data.errorCode}"
        data.format == ClipboardMsg.Format.FILES -> "剪贴板里的文件要走文件管理下载"
        else -> "剪贴板：已取到 ${data.total} 字节"
    }
}
