package com.nycdesk.app.view

import com.nycdesk.app.media.VideoSize

/**
 * 首帧前 PARTIAL 占位文案的拼装（纯 Kotlin，JVM 单测可跑）。
 *
 * 为什么要把读数写进那块占位：用户停在「等待远端 H.264 画面」时，App 里没有任何地方
 * 能看出卡在哪一步——是帧根本没到、帧到了但解码器起不来、还是解码器报错。三类原因
 * 对应三种完全不同的修法，而旧版这些信息只进 logcat，用户拿不到，等于没有。
 * 占位本来就在屏幕正中央，是没画面时唯一确定会显示的东西，把读数放这里最省事。
 *
 * 为什么是「每秒一刷」而不是「每帧一刷」：帧率未知（远端可能 5fps 也可能 60fps），
 * 按帧刷会把 UI 线程拖进无谓的布局；更关键的是——帧**不来**的时候按帧刷就永远不更新，
 * 而那正是最需要读数的时候。一秒一次既够用户念，也够看清计数在不在涨。
 *
 * 本文件**不得** import 任何 `android.*` 类型：这里只拼字符串，放 JVM 单测里跑。
 */

/** 断开状态下的原文（不含读数）：首帧前占位的标题与解释。 */
const val PARTIAL_HEADER = "PARTIAL：等待远端 H.264 画面\n（收到完整帧并解码上屏后自动撤掉此提示）"

/** 一次读数快照：只带 UI 需要的字段，方便单测逐字段构造。 */
data class VideoDiagSnapshot(
    val frameCount: Int,
    val firstFrameRendered: Boolean,
    val droppedTimeout: Int,
    val droppedMismatch: Int,
    val droppedStream: Int,
    val droppedOverflow: Int,
    val decoderStarted: Boolean,
    val size: VideoSize?,
    val error: String?,
)

/**
 * 拼出占位文案。[snapshot] 为 null（未连接）时返回不含读数的原文。
 *
 * `error` 是 `VideoDecoder.onError` 的**原文**，不截断：用户念给我们的就是这句话，
 * 截到 80 字可能正好把「哪个 MediaCodec 错误码」切掉，那等于没给。
 */
fun videoPlaceholderText(snapshot: VideoDiagSnapshot?): String {
    if (snapshot == null) return PARTIAL_HEADER
    val size = snapshot.size?.let { "${it.width}×${it.height}" } ?: "未上报"
    val decoder = when {
        // 报过错就优先显示错误：解码器起来了但立刻抛异常时，「已启动」是假象。
        snapshot.error != null -> "错误: ${snapshot.error}"
        snapshot.decoderStarted -> "已启动 $size"
        else -> "未启动"
    }
    return buildString {
        append(PARTIAL_HEADER)
        append('\n')
        append("收帧 ${snapshot.frameCount} · 首帧=${if (snapshot.firstFrameRendered) "有" else "无"} · ")
        append("drop 超时=${snapshot.droppedTimeout} 错片=${snapshot.droppedMismatch} ")
        append("流=${snapshot.droppedStream} 溢出=${snapshot.droppedOverflow}")
        append('\n')
        append("解码器: $decoder")
    }
}

/**
 * 几何读数末尾那一段「这一帧画成什么样」：渲染矩形的像素尺寸 + 等比与否 + 黑边/裁切。
 *
 * 为什么它必须在读数里（而不是只写日志）：真机验收只能看这一行字，而「画面被拉宽」在截图
 * 上得靠肉眼量；写成 `绘 908×551 等比 上下黑边` 之后是一眼可判的事实（NYCD-149）。
 *
 * 偏差超过千分之一才写「非等比」：更小的差来自编码端的偶数对齐，不是变形。
 * 帧尺寸未知时**不给**等比结论 —— 那一刻形状只是 16:9 兜底，说「等比」等于报假。
 *
 * 最后那段 `ack桌面 … ≠ …` 是给谎报的 ack 留的现场证据：整帧时被控端声明的桌面宽度
 * 必须等于帧宽，不等就说明它对「我发的是哪一块」说了错话（2026-12-05 真机就是这种形态）。
 * 裁剪帧不比：那时帧的像素是 `out_*`，与桌面不是同一刻度。
 */
fun renderSummaryText(
    fit: LetterboxFit,
    viewportWidth: Double,
    viewportHeight: Double,
    frameWidth: Int?,
    frameHeight: Int?,
    ackDesktopWidth: Int?,
    ackDesktopHeight: Int?,
    derivedDesktopWidth: Int?,
    sourceIsFull: Boolean,
): String {
    if (fit.isEmpty) return ""
    val text = StringBuilder("绘 ")
    text.append(Math.round(fit.contentWidth)).append('×').append(Math.round(fit.contentHeight))
    val drift = VideoGeometry.aspectDrift(fit, frameWidth, frameHeight)
    if (!drift.isNaN()) {
        if (drift <= 1e-3) {
            text.append(" 等比")
        } else {
            text.append(" 非等比 ").append(String.format(java.util.Locale.US, "%.2f", drift * 100.0)).append('%')
        }
    }
    text.append(
        when {
            fit.contentWidth > viewportWidth + SUBPIXEL_PX || fit.contentHeight > viewportHeight + SUBPIXEL_PX ->
                " 裁切"
            fit.contentWidth < viewportWidth - SUBPIXEL_PX && fit.contentHeight < viewportHeight - SUBPIXEL_PX ->
                " 四周黑边"
            fit.contentHeight < viewportHeight - SUBPIXEL_PX -> " 上下黑边"
            fit.contentWidth < viewportWidth - SUBPIXEL_PX -> " 左右黑边"
            else -> ""
        },
    )
    if (sourceIsFull && ackDesktopWidth != null && derivedDesktopWidth != null &&
        Math.abs(ackDesktopWidth - derivedDesktopWidth) > 2
    ) {
        text.append(" · ack桌面 ").append(ackDesktopWidth).append('×').append(ackDesktopHeight)
            .append(" ≠ ").append(derivedDesktopWidth)
    }
    return text.toString()
}

/** 亚像素判定：半个像素以内算「没留边」（与 `RemoteViewport` 的回弹收尾同口径）。 */
private const val SUBPIXEL_PX = 0.5
