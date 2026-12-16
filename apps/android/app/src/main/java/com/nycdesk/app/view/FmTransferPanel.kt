package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import com.nycdesk.app.R
import com.nycdesk.app.files.fmFormatSize
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage

/** 上传/下载进度展示独立成组件，避免页面外壳承担传输行细节。 */
internal class FmTransferPanel(private val context: Context, private val ui: Ui) {
    fun render(box: LinearLayout, snapshot: FileTransferSnapshot) {
        box.removeAllViews()
        val visible = snapshot.rows.filter { it.active }.take(2) +
            snapshot.rows.filterNot { it.active }.take(1)
        if (visible.isEmpty()) return
        box.addView(fmText(context, ui, "文件传输", 11f, R.color.nyc_text_muted).apply {
            typeface = android.graphics.Typeface.DEFAULT_BOLD
            setPadding(0, ui.dp(4), 0, ui.dp(4))
        })
        visible.forEach { box.addView(transferRow(it)) }
    }

    private fun transferRow(row: TransferRow): View {
        val label = when (row.stage) {
            TransferStage.HASHING -> "正在校验文件"
            TransferStage.OFFERING -> "正在建立传输"
            TransferStage.SENDING -> if (row.inbound) "正在下载" else "正在上传"
            TransferStage.VERIFYING -> "正在校验完整性"
            TransferStage.DONE -> "传输完成"
            TransferStage.FAILED -> "传输失败"
            TransferStage.CANCELLED -> "已取消"
        }
        val box = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(ui.dp(8), ui.dp(5), ui.dp(8), ui.dp(5))
            background = context.getDrawable(R.drawable.bg_card)
        }
        val top = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(
            fmText(context, ui, row.name, 11f, R.color.nyc_text),
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        top.addView(
            fmText(
                context,
                ui,
                label,
                10f,
                if (row.stage == TransferStage.FAILED) R.color.nyc_danger else R.color.nyc_text_muted,
            ),
        )
        box.addView(top)
        if (row.totalBytes > 0L) {
            val percent = (row.sentBytes * 100 / row.totalBytes).coerceIn(0L, 100L)
            box.addView(
                fmHint(context, ui, "${fmFormatSize(row.sentBytes)} / ${fmFormatSize(row.totalBytes)} · $percent%"),
            )
        }
        if (row.detail.isNotEmpty() && row.stage != TransferStage.SENDING) {
            box.addView(fmHint(context, ui, row.detail))
        }
        return box
    }
}
