package com.nycdesk.app.view

/**
 * 摄像头「没有画面」时那句话（纯字符串，JVM 单测钉死）。
 *
 * 为什么单独一层：2026-12-09 的现场是**小窗一直写「等待画面…」，日志一行错误都没有** ——
 * 用户读到的信息量为零，维护者也无从下手。而「没有画面」其实是四种完全不同的病，
 * 处置也完全不同：
 *
 *  1. 解码器/Surface 没建起来 → 主控端自己的问题（布局、Surface 生命周期）；
 *  2. 被控端一帧都没发 → 对端没采到，或画面通道被挤掉；
 *  3. 帧到了但一帧都没解出来 → 码流里没有可解码的关键帧，或解码器与码流不匹配
 *     （2026-12-09 实测就是这个：宿主漏了关键帧位，线上全是 delta 帧）；
 *  4. 解码器直接报错 → 把它的原话带上。
 *
 * 四种都挂在同一句抬头底下（「摄像头画面解码没能启动：」），句子后面才是原因 ——
 * 用户只需要认一句抬头，维护者看冒号后面那半句。
 */
object CameraProblemText {

    const val PREFIX = "摄像头画面解码没能启动："

    const val NO_SURFACE_REASON = "画面输出还没就绪（小窗的 Surface 或解码器没建起来）"
    const val NO_FRAMES_REASON = "被控端一帧都没发过来（对端没采到，或画面通道被挤掉）"
    const val NOT_DECODABLE_REASON =
        "已经收到 %d 帧，但一帧都没解出来（码流里没有可解码的关键帧，或解码器与它不匹配）"

    /**
     * @param hasDecoder 当前是否绑着一个解码器（`cameraDecoderSlot.current() != null`）
     * @param framesSeen 装配器交出来的整帧数（>0 说明**包是到的**）
     * @param decoderError 解码器自己报的原因（null = 没报错）
     */
    fun reason(hasDecoder: Boolean, framesSeen: Long, decoderError: String? = null): String {
        val detail = decoderError?.trim()?.takeIf { it.isNotEmpty() }
        if (detail != null) {
            return PREFIX + "解码器报错（" + detail + "）"
        }
        if (!hasDecoder) {
            return PREFIX + NO_SURFACE_REASON
        }
        if (framesSeen <= 0L) {
            return PREFIX + NO_FRAMES_REASON
        }
        return PREFIX + String.format(NOT_DECODABLE_REASON, framesSeen)
    }
}
