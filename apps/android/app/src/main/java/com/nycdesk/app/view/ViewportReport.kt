package com.nycdesk.app.view

import com.nycdesk.app.input.InputMapper
import kotlin.math.roundToInt

/**
 * 一次 `session.viewport` 上报的线上字段：与 `Msg.viewport` 的入参逐项对应、刻度相同
 * （归一矩形 0..10000，`device_*` 是设备像素）。
 *
 * 为什么要有这个值对象：上报的触发点是**布局 pass**（转屏、窗口尺寸变化、画面重排各来一次），
 * 而布局 pass 既可能真的换了几何，也可能只是某个控件重写了一遍文本 —— 光看"布局跑了"分不清。
 * 把"这次要报的到底是什么"收成一个可比较的值，上报才能是**几何的函数**而不是布局事件的回响。
 *
 * 2026-12-02 的 3.3Hz 自激就是后者：`ack → 重写面板文本 → requestLayout → 布局 pass →
 * 上报 → ack`，每轮恰好耗掉 reporter 的 300ms 防抖窗口，于是无手势时也每 0.3s 一对
 * `viewport_out`/`viewport_ack`（NYCD-105）。
 */
data class ViewportReport(
    val left: Int,
    val top: Int,
    val width: Int,
    val height: Int,
    val devicePxWidth: Int,
    val devicePxHeight: Int,
    val scale: Double,
)

/**
 * 当前几何 → 上报值。框尺寸非法（还没布局完）时返回 null：宁可这一拍不报，也不要发一条
 * 0×0 的可视区 —— 被控端只能按整帧处理，等于白换一次编码分辨率。
 *
 * 刻度与主控端的其它归一量一致（`InputMapper.NORM_MAX`）：两端各写一遍换算就会出现
 * "本端按 10000 刻度、被控端按 65535 刻度"的错位。
 *
 * **永远报整块桌面**（`0,0,10000,10000`）。2026-12-19 之前这里还有一个「带宽不足且静止
 * 就只报可视区那一块（裁剪）」的分支，它让被控端只发用户正在看的那一块；那个判据读的是
 * 被控端自适应控制器的**输出**（目标码率），而目标码率又受主控端报回去的 `device_px`
 * 影响 —— 两个控制环互相喂，现场在用户完全不碰屏幕时一秒内让编码器在
 * 1920→1216→1020→1920 之间重配三次（NYCD-312，见 `currentViewportReport` 的取证）。
 * 裁剪省下的带宽，被控端自己的分辨率阶梯本来就在省；主控端再叠一层只会自己喂自己。
 */
fun RemoteViewport.report(boxWidth: Double, boxHeight: Double): ViewportReport? {
    if (boxWidth <= 0.0 || boxHeight <= 0.0) return null
    val (pxWidth, pxHeight) = fullDevicePixels(boxWidth, boxHeight)
    if (pxWidth <= 0.0 || pxHeight <= 0.0) return null
    return ViewportReport(
        left = 0,
        top = 0,
        width = InputMapper.NORM_MAX,
        height = InputMapper.NORM_MAX,
        devicePxWidth = pxWidth.roundToInt().coerceIn(2, MAX_DEVICE_PX),
        devicePxHeight = pxHeight.roundToInt().coerceIn(2, MAX_DEVICE_PX),
        scale = scale,
    )
}

/**
 * 上报去重闸门：**同一份几何只登记一次**。
 *
 * 它断的是这样一条闭环（2026-12-02 真机实测 3.3Hz，NYCD-105）：
 *   收 ack → `refreshGeometry()` 重写面板文本 → `TextView.setText` 触发 `requestLayout`
 *   → `stage` 布局 pass → 布局监听器喊"几何变了" → 防抖 300ms 后上报 → 宿主回 ack → …
 * 闭环里没有任何一步在说谎，错的是"布局 pass 被当成了几何变化"这个假设。
 *
 * 为什么不是加节流：节流只会让闭环变慢，ack 依然被当成几何变化的信号；而"同一份几何
 * 不值得再报一次"是**语义**上的判断 —— 上报的内容没变，就没有新事实要告诉被控端。
 */
class ViewportReportGate {
    private var last: ViewportReport? = null

    /** 这份几何是新的吗？true = 登记一次上报；false = 与上一份逐字段相同，什么都不做。 */
    fun accept(report: ViewportReport?): Boolean {
        if (report == null) return false
        if (report == last) return false
        last = report
        return true
    }

    /**
     * 忘掉上一份。两个场景共用：
     *   * 这条上报**没发出去**（通道已坏）：下次同样的几何还得能重发，否则一次断链会把可视区永久卡在旧窗口上；
     *   * 换了会话：新的被控端还不知道我们在看哪一块。
     */
    fun reset() {
        last = null
    }
}

/** `device_px_*` 是 u16 字段：报 65535 以上会被截断，钳在 u16 以内留一格给边界。 */
private const val MAX_DEVICE_PX = 65534
