package com.nycdesk.app.net.host

import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import java.nio.charset.StandardCharsets

/**
 * 会话输入帧 → [InputSink] 调用的唯一翻译点。
 *
 * ## 单位与编号（实现方必须按这一份读）
 *
 * - **坐标**：`onPointer` 的 `x/y` 是**归一化 0..1**（协议里 `x_norm/y_norm` 的 0..10000 除以 10000），
 *   不是像素。被控端屏幕有几块、多大、什么旋转，只有注入实现知道；在这里换成像素就等于
 *   把"哪块屏"的假设写死在会话层。`deltaX/deltaY` 是协议里的 `dx/dy`（相对位移，原值）。
 * - **按钮**：0 = None，1 = Left，2 = Right，3 = Middle，4 = X1，5 = X2（协议 `MouseButton`
 *   的 wire 名按这个顺序映射）。
 * - **按键**：`onKey` 的第一个参数用 [KEY_DOWN] / [KEY_UP] / [KEY_TEXT]，`keysym` 装的是协议里的
 *   `scan_code`（set-1 扫描码），文本注入走 [KEY_TEXT] 且 `text` 非空、`keysym = 0`。
 *   协议里的 `modifiers` 位掩码在这个接口里**没有承载字段**（签名由规格固定），
 *   主控端会把修饰键作为独立的 Key 帧发过来；实现方不得假设 `modifiers` 已被合并。
 * - **滚轮**：`onWheel(deltaX, deltaY)`，`deltaX` = `hwheel`，`deltaY` = `wheel`，符号沿用协议
 *   （正值 = 内容向右 / 向下移动），单位是 120 的倍数。
 *
 * ## 为什么判别放在这里
 *
 * 会话消息线上是裸 JSON（没有 id 信封），只能按"有哪些键"区分。这套判别与 native
 * `protocol_dispatch.hpp` 的 `Is*Json` 同一口径；漏判的后果不是"少一个功能"，而是
 * 一条 `keyframe_request` 被当成 BYE，会话直接关掉。
 */
object HostInput {

    const val ACTION_MOVE: Int = 0
    const val ACTION_DOWN: Int = 1
    const val ACTION_UP: Int = 2

    const val KEY_DOWN: Int = 0
    const val KEY_UP: Int = 1
    const val KEY_TEXT: Int = 2

    const val BUTTON_NONE: Int = 0
    const val BUTTON_LEFT: Int = 1
    const val BUTTON_RIGHT: Int = 2
    const val BUTTON_MIDDLE: Int = 3
    const val BUTTON_X1: Int = 4
    const val BUTTON_X2: Int = 5

    /** 一条已经翻译好的输入动作；[Ignore] 表示"不是输入消息"。 */
    sealed class Event {
        data class Pointer(
            val action: Int,
            val x: Float,
            val y: Float,
            val button: Int,
            val deltaX: Float,
            val deltaY: Float,
        ) : Event()

        data class Key(val action: Int, val keysym: Int, val text: String?) : Event()

        data class Wheel(val deltaX: Int, val deltaY: Int) : Event()

        object ReleaseAll : Event()

        /** 不是输入消息（bye / 媒体开关 / 未知帧）。由 [HostSession] 另行处理。 */
        object Ignore : Event()
    }

    /** 把一帧裸 JSON 翻成 [Event]。解析不了或不是输入消息一律 [Event.Ignore]，从不抛。 */
    fun parse(frame: ByteArray): Event {
        val text = String(frame, StandardCharsets.UTF_8)
        val root = try {
            Json.parse(text) as? Map<*, *> ?: return Event.Ignore
        } catch (_: RuntimeException) {
            return Event.Ignore
        }
        val kind = root.str("kind")
        if (kind != null) {
            return when (kind) {
                "MouseMove" -> {
                    val xNorm = root.long("x_norm")
                    val yNorm = root.long("y_norm")
                    Event.Pointer(
                        action = ACTION_MOVE,
                        x = xNorm?.let { (it.coerceIn(0, 10_000)) / 10_000f } ?: -1f,
                        y = yNorm?.let { (it.coerceIn(0, 10_000)) / 10_000f } ?: -1f,
                        button = BUTTON_NONE,
                        deltaX = (root.long("dx") ?: 0L).toFloat(),
                        deltaY = (root.long("dy") ?: 0L).toFloat(),
                    )
                }
                "MouseButton" -> Event.Pointer(
                    action = if (root["down"] == true) ACTION_DOWN else ACTION_UP,
                    x = -1f,
                    y = -1f,
                    button = buttonOf(root.str("button")),
                    deltaX = 0f,
                    deltaY = 0f,
                )
                "MouseWheel" -> Event.Wheel(
                    deltaX = (root.long("hwheel") ?: 0L).toInt(),
                    deltaY = (root.long("wheel") ?: 0L).toInt(),
                )
                "Key" -> Event.Key(
                    action = if (root["down"] == true) KEY_DOWN else KEY_UP,
                    keysym = (root.long("scan_code") ?: 0L).toInt(),
                    text = null,
                )
                "ReleaseAll" -> Event.ReleaseAll
                else -> Event.Ignore
            }
        }
        if (root["text"] != null && root["seq"] != null) {
            val textValue = root.str("text").orEmpty()
            return if (textValue.isEmpty()) Event.Ignore else Event.Key(KEY_TEXT, 0, textValue)
        }
        return Event.Ignore
    }

    private fun buttonOf(name: String?): Int = when (name) {
        "Left" -> BUTTON_LEFT
        "Right" -> BUTTON_RIGHT
        "Middle" -> BUTTON_MIDDLE
        "X1" -> BUTTON_X1
        "X2" -> BUTTON_X2
        else -> BUTTON_NONE
    }
}

/**
 * 把 [HostInput.Event] 落到 [InputSink]，并维护"最后一次绝对位置"。
 *
 * 为什么按钮/滚轮也要带坐标：接口只给了一个 `onPointer`，而被控端的注入实现往往要在
 * 按下之前把光标移到那个点。协议里 `MouseButton` 帧可以不带坐标，所以宿主记住上一条
 * `MouseMove` 的位置；否则实现方只能自己再记一份，两份状态迟早不一致。
 *
 * `seq` 去重：协议要求单调递增，乱序/重复必须丢（网络重传与多腿竞速都会造出重复帧）。
 * 丢弃只计数，不报错——这是正常现象，不是注入失败。
 */
class HostInputDispatcher(private val sink: InputSink) {

    var lastX: Float = 0f
        private set
    var lastY: Float = 0f
        private set

    var applied: Long = 0L
        private set
    var rejected: Long = 0L
        private set
    var droppedStale: Long = 0L
        private set
    var releaseAllCount: Long = 0L
        private set

    private var lastInputSeq: Long = -1L
    private var lastTextSeq: Long = -1L

    /**
     * 是否把这条事件交给了注入端（[HostInput.Event.Ignore] 与过期 seq 返回 false）。
     *
     * 键盘/鼠标与文本各自独立编号（protocol.toml 的 session.text 明写"与 session.input
     * 各自独立编号"），所以两条序号线必须分开记。合成一条的后果是：输入已经发到 seq 50 时，
     * 第一条 text（seq=1）会被当成过期丢掉——用户打的中文一个都进不去。
     */
    fun dispatch(event: HostInput.Event, seq: Long? = null): Boolean {
        if (seq != null) {
            val isText = event is HostInput.Event.Key && event.action == HostInput.KEY_TEXT
            val previous = if (isText) lastTextSeq else lastInputSeq
            if (seq <= previous) {
                droppedStale++
                return false
            }
            if (isText) lastTextSeq = seq else lastInputSeq = seq
        }
        return when (event) {
            is HostInput.Event.Pointer -> {
                if (event.x >= 0f && event.y >= 0f) {
                    lastX = event.x
                    lastY = event.y
                }
                sink.onPointer(
                    event.action,
                    lastX,
                    lastY,
                    event.button,
                    event.deltaX,
                    event.deltaY,
                )
                applied++
                true
            }
            is HostInput.Event.Key -> {
                sink.onKey(event.action, event.keysym, event.text)
                applied++
                true
            }
            is HostInput.Event.Wheel -> {
                sink.onWheel(event.deltaX, event.deltaY)
                applied++
                true
            }
            HostInput.Event.ReleaseAll -> {
                sink.releaseAll()
                releaseAllCount++
                applied++
                true
            }
            HostInput.Event.Ignore -> false
        }
    }
}
