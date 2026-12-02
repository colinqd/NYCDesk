package com.nycdesk.app.net

import com.nycdesk.app.view.SourceRect

/**
 * 被控端对一次 viewport 上报的回答（`session.viewport_ack`，id=33，schema_rev 22）。
 *
 * 为什么要把它单独成型而不是直接把 JSON 丢给 UI：UI 要的是三个**换算后**的结论 ——
 * 这一帧覆盖桌面哪一块（[source]）、该不该零缩放直出（[isOneToOne]）、没裁成是为什么
 * （[reason]）。让每个使用点各自换算一遍，就会出现"画面按一种口径摆、落点按另一种口径算"。
 */
data class ViewportAck(
    val seq: Long,
    /** 采集帧（被控端那块屏的物理像素）。裁剪窗口是它的子矩形。 */
    val sourceWidth: Int,
    val sourceHeight: Int,
    val cropX: Int,
    val cropY: Int,
    val cropWidth: Int,
    val cropHeight: Int,
    /** 实际编码输出尺寸（偶数）。等于 [cropWidth]/[cropHeight] 时是原生像素。 */
    val outWidth: Int,
    val outHeight: Int,
    /** wire 名：Normal / Bandwidth / Geometry / Static。 */
    val reason: String,
) {
    /** 这一帧覆盖桌面的哪一块（归一化）。退化输入回整帧，见 [SourceRect.fromCrop]。 */
    val source: SourceRect
        get() = SourceRect.fromCrop(sourceWidth, sourceHeight, cropX, cropY, cropWidth, cropHeight)

    /** 这次是真的裁了（不是整帧）。 */
    val cropped: Boolean
        get() = cropWidth > 0 && cropHeight > 0 &&
            (cropWidth < sourceWidth || cropHeight < sourceHeight)

    /**
     * 输出是不是**原生像素**：没有放大也没有降采样。
     *
     * 判据是"输出尺寸 == 裁剪窗口尺寸"，而不是"输出 == 可视区像素"：带宽不足时被控端会
     * 保住窗口、只降输出（reason=Bandwidth），那种情况下游不该被当成 1:1 —— 它确实被
     * 重采样过了。
     */
    val isOneToOne: Boolean
        get() = cropped && outWidth == cropWidth && outHeight == cropHeight

    /** 给面板/日志看的一句话（不含任何"已生效"的推断）。 */
    fun describe(): String = when {
        !cropped -> "整帧 ${sourceWidth}x$sourceHeight → ${outWidth}x$outHeight（$reason）"
        else ->
            "裁剪 ${cropX},${cropY} ${cropWidth}x$cropHeight → ${outWidth}x$outHeight" +
                "（${reason}${if (isOneToOne) "，原生像素" else ""}）"
    }
}
