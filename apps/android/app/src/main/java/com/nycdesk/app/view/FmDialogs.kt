package com.nycdesk.app.view

import android.app.AlertDialog
import android.content.Context
import android.os.Handler
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import com.nycdesk.app.files.FmConflict
import com.nycdesk.app.files.FmConflictAnswer
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.files.fmConflictLabel
import com.nycdesk.app.files.fmDescribeError
import java.io.File
import java.util.concurrent.CountDownLatch

/**
 * 文件管理页的四个对话框：新建/改名/复制目标/删除确认，以及同名冲突。
 *
 * 冲突对话框的默认是「跳过」：覆盖是不可逆的，不该是回车就中的默认值；
 * 三个选项与「对本次全部应用」必须在**同一个**对话框里（120 个文件的批量不能被问 120 次）。
 */
class FmDialogs(private val context: Context, private val ui: Ui) {

    fun promptNewFolder(onName: (String) -> Unit) {
        val input = EditText(context).apply { hint = "文件夹名字" }
        AlertDialog.Builder(context)
            .setTitle("新建文件夹")
            .setView(input)
            .setNegativeButton("取消", null)
            .setPositiveButton("创建") { _, _ -> onName(input.text.toString()) }
            .show()
    }

    fun promptRename(initial: String, onName: (String) -> Unit) {
        val input = EditText(context).apply { setText(initial) }
        AlertDialog.Builder(context)
            .setTitle("重命名")
            .setView(input)
            .setNegativeButton("取消", null)
            .setPositiveButton("改名") { _, _ -> onName(input.text.toString()) }
            .show()
    }

    /** 目录选择器：直接浏览可用文件夹，不再要求用户手输绝对路径。 */
    fun pickDirectory(
        start: File,
        store: LocalFileStore,
        allowedRoot: File,
        onTarget: (File) -> Unit,
    ) {
        val rootPath = canonicalPath(allowedRoot)
        fun show(directory: File) {
            val directoryPath = canonicalPath(directory)
            if (directoryPath != rootPath && !directoryPath.startsWith(rootPath + File.separator)) return
            val listing = runCatching { store.list(directory).filter { it.isDir } }
            if (listing.isFailure) {
                AlertDialog.Builder(context)
                    .setTitle("无法读取目标目录")
                    .setMessage(fmDescribeError(listing.exceptionOrNull()!!))
                    .setPositiveButton("返回", null)
                    .show()
                return
            }
            val folders = listing.getOrThrow()
            val names = folders.map { it.name }.toTypedArray()
            val parent = directory.parentFile?.takeIf {
                it != directory && (canonicalPath(it) == rootPath || canonicalPath(it).startsWith(rootPath + File.separator))
            }
            AlertDialog.Builder(context)
                .setTitle("选择目标文件夹")
                .setMessage(directory.absolutePath)
                .setItems(names) { _, which ->
                    if (which in folders.indices) show(File(directory, folders[which].name))
                }
                .setNeutralButton(if (parent == null) "已到顶层" else "上一级") { _, _ ->
                    if (parent != null) show(parent)
                }
                .setNegativeButton("取消", null)
                .setPositiveButton("选择此处") { _, _ -> onTarget(directory) }
                .show()
        }
        show(start)
    }

    private fun canonicalPath(file: File): String =
        runCatching { file.canonicalPath }.getOrElse { file.absolutePath }

    fun promptRemoteTarget(initial: String, onTarget: (String) -> Unit) {
        val input = EditText(context).apply {
            setText(initial)
            hint = "被控端相对路径，例如 Documents/Backup"
            isSingleLine = true
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle("移动到被控端目录")
            .setMessage("请输入被控端允许访问根目录下的相对路径。输入 . 表示根目录。")
            .setView(input)
            .setNegativeButton("取消", null)
            .setPositiveButton("移动", null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val raw = input.text.toString().trim().trim('/')
                val segments = raw.split('/')
                val invalid = raw.isNotEmpty() && raw != "." && (
                    raw.contains(92.toChar()) ||
                        segments.any { segment ->
                            segment.isEmpty() || segment == "." || segment == ".." ||
                                segment.contains(':') || segment.endsWith(' ') || segment.endsWith('.') ||
                                segment.any { it.isISOControl() }
                        }
                    )
                if (invalid) {
                    input.error = "路径必须是安全的相对目录，不能包含 .、..、反斜杠或空路径段"
                } else {
                    onTarget(raw.ifEmpty { "." })
                    dialog.dismiss()
                }
            }
        }
        dialog.show()
    }

    fun confirmDelete(count: Int, directoryCount: Int, onConfirm: () -> Unit) {
        val detail = buildString {
            append("将永久删除 $count 项（不进回收站，无法还原）")
            if (directoryCount > 0) append("；其中 $directoryCount 个目录会连同里面的内容一起删掉")
            append("。")
        }
        AlertDialog.Builder(context)
            .setTitle("永久删除这些项目？")
            .setMessage(detail)
            .setNegativeButton("取消", null)
            .setPositiveButton("删除") { _, _ -> onConfirm() }
            .show()
    }

    /**
     * 同名冲突。**由后台线程调用**：本方法在 UI 线程弹框并等用户选（latch）。
     * 对话框被取消/返回 = 跳过这一条（不覆盖）。
     */
    fun chooseConflict(name: String, handler: Handler): FmConflictAnswer {
        val latch = CountDownLatch(1)
        var policy = FmConflict.SKIP
        var applyToAll = false
        val applyBox = CheckBox(context).apply { text = "对本次全部应用" }
        val group = RadioGroup(context).apply { orientation = RadioGroup.VERTICAL }
        val choices = listOf(FmConflict.SKIP, FmConflict.OVERWRITE, FmConflict.RENAME)
        for ((index, choice) in choices.withIndex()) {
            group.addView(RadioButton(context).apply {
                id = index
                text = fmConflictLabel(choice)
                isChecked = index == 0
            })
        }
        val box = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(ui.dp(16), ui.dp(4), ui.dp(16), ui.dp(4))
            addView(TextView(context).apply {
                text = "目标里已经有「$name」。"
                textSize = 12f
            })
            addView(group)
            addView(applyBox)
        }
        handler.post {
            AlertDialog.Builder(context)
                .setTitle("同名冲突")
                .setView(box)
                .setPositiveButton("确定") { _, _ ->
                    policy = when (group.checkedRadioButtonId) {
                        1 -> FmConflict.OVERWRITE
                        2 -> FmConflict.RENAME
                        else -> FmConflict.SKIP
                    }
                    applyToAll = applyBox.isChecked
                    latch.countDown()
                }
                .setNegativeButton("取消") { _, _ -> latch.countDown() }
                .setOnCancelListener { latch.countDown() }
                .show()
        }
        latch.await()
        return FmConflictAnswer(policy, applyToAll)
    }
}
