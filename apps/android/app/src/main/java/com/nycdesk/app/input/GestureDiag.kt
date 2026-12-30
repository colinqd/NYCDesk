package com.nycdesk.app.input

import java.util.Locale

/**
 * 手势此刻的判定结果（诊断叠加层与 logcat 共用的一口径）。
 *
 * 为什么要单独成一个枚举而不是散在几个布尔里：用户报「双指拖动不出滚轮」时，
 * 真正要回答的是**这一下被判成了什么**——判成缩放、判成平移、还是根本没进双指分支，
 * 三者的修法完全不同。让判定器自己给出这个词，界面和日志才说的是同一件事。
 */
enum class GestureVerdict(val label: String) {
    /** 无手指。 */
    IDLE("空"),
    /** 单指（点击/长按/拖动那段）。 */
    SINGLE("单指"),
    /** 双指已落下但两个进度都没到 1.0。 */
    UNDECIDED("未定"),
    /** 滚远端页面。 */
    SCROLL("滚动"),
    /** 本地缩放。 */
    ZOOM("缩放"),
    /** 平移本端视口（放大态）。 */
    PAN("平移"),
}

/**
 * 这场手势走的是哪条通道。
 *
 * 为什么要它：用户说「滚不动」时，第一个要排掉的就是「他以为在用四指，其实手指数不够」——
 * 判定结果（滚动/缩放/平移）只说得清「判成了什么」，说不清「你用的是哪条路」。
 * 四指才是滚轮/中键通道；让给系统截屏的手势静默、无通道。
 */
enum class GestureChannel(val label: String) {
    /** 无手指（含让给系统截屏的手势静默期：App 侧无通道）。 */
    NONE("空"),
    /** 单指：光标/点击/拖动。 */
    SINGLE("单指"),
    /** 双指：滚动 / 捏合 / 放大态平移，由仲裁决定。 */
    TWO("双指"),
    /** 四指：无条件滚轮（阈值内轻触 = 中键）。 */
    FOUR("四指"),
}

/**
 * 手势现场快照：诊断叠加层（[com.nycdesk.app.view.InputPadView]）与判定日志读取的同一份数据。
 *
 * 只装「解释判定所需」的量，不装坐标/时间戳：它是给人看的，多一个数就多一份读错的机会。
 */
data class GestureDiag(
    /** 当前通道（单指/双指/四指）。 */
    val channel: GestureChannel,
    /** 此刻屏上的手指数（0..N；四指通道 ≥ 4，其余按实际手指数记）。 */
    val pointers: Int,
    val verdict: GestureVerdict,
    /** 间距进度：|Δspan| / pinchSlop，≥1.0 才算「在捏」。 */
    val pinchProgress: Float,
    /** 中点进度：max(|Δmx|, |Δmy|) / tapSlop，≥1.0 才算「在划」。 */
    val scrollProgress: Float,
    /** 本次手势已发出的纵向/横向格数（诊断与验收统计用，不是协议量）。 */
    val wheelNotches: Int,
    val hWheelNotches: Int,
) {
    /** 叠加层上的一行：把「判定」和「凭什么这么判」摆在一起。 */
    fun summary(): String =
        "通道 ${channel.label} · 触点 $pointers · 判定 ${verdict.label} · " +
            "间距${progress(pinchProgress)}/中点${progress(scrollProgress)} · " +
            "滚轮${wheelNotches}格/横${hWheelNotches}格"

    /** 叠加层的第一行：通道与判定（用户最先要确认的就是「我走的是哪条路」）。 */
    fun channelLine(): String = "通道 ${channel.label} · 触点 $pointers · 判定 ${verdict.label}"

    /** 叠加层的第二行：判定依据与已发格数。 */
    fun detailLine(): String =
        "间距${progress(pinchProgress)}/中点${progress(scrollProgress)} · " +
            "滚轮${wheelNotches}格/横${hWheelNotches}格"

    private fun progress(value: Float): String = String.format(Locale.US, "%.2f", value)
}
