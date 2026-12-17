package com.nycdesk.app.view

import com.nycdesk.app.files.FmConflict

import com.nycdesk.app.files.FmConflictAnswer
import com.nycdesk.app.files.fmConflictLabel

import android.app.AlertDialog
import android.content.Context
import android.os.Handler
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import java.io.File
import java.util.concurrent.CountDownLatch

/** 用户在冲突对话框里的选择（[applyToAll] = 本批剩下的同名冲突不再问）。 */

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

    fun promptCopyTarget(initial: String, onTarget: (File) -> Unit) {
        val input = EditText(context).apply {
            setText(initial)
            hint = "目标目录（绝对路径）"
        }
        AlertDialog.Builder(context)
            .setTitle("复制到…")
            .setView(input)
            .setNegativeButton("取消", null)
            .setPositiveButton("复制") { _, _ -> onTarget(File(input.text.toString().trim())) }
            .show()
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
