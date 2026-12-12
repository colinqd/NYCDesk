package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileRejectReason

/**
 * 「原因 → 文案」对照表（COL-98 的落地：失败绝不许显示成成功，"被拒"也不许折叠成"失败"）。
 *
 * 为什么这张表必须有五个不同的句子：五个 [FileRejectReason] 对应**五种不同的用户动作** ——
 * 换目录 / 去对端开授权 / 稍后再试 / 放弃这个文件 / 升级对端。把它们压成一句"传输失败"，
 * 用户唯一能做的就是再点一次，而再点一次只在 Busy 那一档有可能是对的。
 *
 * 文案里必须同时给出「发生了什么」与「下一步做什么」：只说"对方拒绝了"和不说没有区别。
 */
object FileTransferText {
    /** file_reject 的五个原因。逐条不同，单测断言任意两条不相等。 */
    fun rejectReason(reason: FileRejectReason): String = when (reason) {
        FileRejectReason.NoSpace -> "对方磁盘空间不足（清理空间或换一个接收目录后重试）"
        FileRejectReason.Denied -> "对方拒绝接收（被控端可能未开启文件接收，或文件名被安全策略拒绝）"
        FileRejectReason.Busy -> "对方正忙，暂时不能接收（稍后重试）"
        FileRejectReason.TooLarge -> "文件超过对方允许接收的大小上限（换一个更小的文件，或让对方调高上限）"
        FileRejectReason.Unsupported -> "对方版本不支持文件传输（被控端需要升级到支持文件通道的版本）"
    }

    /** 结局原因。每一档都带下一步动作。 */
    fun failure(failure: FileSendFailure): String = when (failure) {
        is FileSendFailure.Rejected -> rejectReason(failure.reason)
        is FileSendFailure.PeerCancelled ->
            "对方中止了传输" + if (failure.reason.isBlank()) "" else "（${failure.reason}）"
        FileSendFailure.LocalCancelled -> "你取消了发送"
        is FileSendFailure.SourceBroken -> "本机读取源文件失败：${failure.detail}"
        is FileSendFailure.PeerResumeAhead ->
            "对方要求的续传起点（${bytes(failure.resumeFrom)}）超过了已发送的 ${bytes(failure.sent)}，" +
                "中间有一段它没收到；请重新发送这一份文件"
        FileSendFailure.VerifyTimeout ->
            "文件已发出，但等不到对方校验完成的确认（超时）；对方可能仍在写盘，请稍后再发一次"
        FileSendFailure.ChannelClosed -> "会话通道已断开，文件没有发完"
    }

    /**
     * 进度行：已发 / 总量 · 速率 · 剩余时间。
     *
     * 速率与剩余时间拿不到时**不写**：写一个 0 B/s 或"剩余 0 秒"会让用户以为传完了。
     */
    fun progress(sent: Long, total: Long, rateBytesPerSecond: Long, etaMs: Long): String {
        val head = "${bytes(sent)} / ${bytes(total)}"
        if (rateBytesPerSecond <= 0) return head
        val rate = "${bytes(rateBytesPerSecond)}/s"
        if (etaMs <= 0) return "$head · $rate"
        return "$head · $rate · 剩余 ${duration(etaMs)}"
    }

    /**
     * 面板里那一行的状态句。成功**只有**在 [TransferRow.stage] 真的落到 [TransferStage.DONE]
     * 时才出现，而 DONE 的唯一来源是对端的校验确认（见 [FileSender.onAccept]）。
     */
    fun status(row: TransferRow): String = when (row.stage) {
        TransferStage.HASHING -> "正在计算文件校验值…"
        TransferStage.OFFERING -> if (row.inbound) "等待对方开始发送…" else "等待对方接受…"
        TransferStage.SENDING -> if (row.inbound) "下载中" else "上传中"
        TransferStage.VERIFYING ->
            if (row.inbound) "已收完，正在校验并落盘…" else "已发完，等待对方校验…"
        // 下载的结局句里带**落盘路径**（那一行 detail 就是它）：只说"已完成"，用户下一步
        // 只能去翻文件管理器。
        TransferStage.DONE -> if (row.inbound) {
            row.detail.ifBlank { "已下载" }
        } else {
            "已完成（对方校验通过）"
        }
        TransferStage.FAILED -> "失败：" + row.detail.ifBlank { "未知原因" }
        TransferStage.CANCELLED -> row.detail.ifBlank { "已取消" }
    }

    /** 常驻入口按钮上的字：无传输就是「📁 文件」，有传输时带数量 —— 入口本身就是状态。 */
    /**
     * 底栏「文件」槽下面的小字。**不带 emoji**：图标由 vector drawable 画（NYCD-142），
     * 文案里再塞一个 📁 就是同一个意思画两遍，而且 emoji 在不同 ROM 上形状/宽度都不一样。
     */
    fun entryLabel(activeCount: Int): String =
        if (activeCount <= 0) ENTRY_LABEL else "$ENTRY_LABEL · $activeCount"

    /** 对端发来的接收要约：文件名与大小必须摆在按钮旁边，别让人点一个不知道多大的"接收"。 */
    fun offer(name: String, size: Long): String = "对方想发来 $name（${bytes(size)}）"

    /** 人体尺度的字节数（1024 进制）。 */
    fun bytes(value: Long): String {
        if (value < 0) return "0 B"
        if (value < 1024) return "$value B"
        if (value < 1024L * 1024L) return scale(value, 1024L, "KB")
        if (value < 1024L * 1024L * 1024L) return scale(value, 1024L * 1024L, "MB")
        return scale(value, 1024L * 1024L * 1024L, "GB")
    }

    private fun scale(value: Long, unit: Long, suffix: String): String {
        val tenths = (value * 10L + unit / 2L) / unit
        return "${tenths / 10}.${tenths % 10} $suffix"
    }

    /** 剩余时间：只到「秒」这一档，一分钟以上就是「N 分」。 */
    fun duration(ms: Long): String {
        val seconds = (ms + 999L) / 1000L
        if (seconds < 60L) return "$seconds 秒"
        val minutes = (seconds + 30L) / 60L
        return "$minutes 分钟"
    }

    /** 常驻入口的固定文案（图标 + 中文：不写只画图标，某些字体的 fallback 里没有那个码位）。 */
    const val ENTRY_LABEL = "文件"
}
