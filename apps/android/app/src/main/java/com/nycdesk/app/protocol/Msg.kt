package com.nycdesk.app.protocol

import com.nycdesk.app.input.InputMapper
import com.nycdesk.app.input.NormalizedPoint

/**
 * 协议消息口径（纯 Kotlin）。
 *
 * MsgID / 字段名 / 枚举 wire 值全部来自 protocol/schema/protocol.toml（schema_rev 3），
 * 与服务端 internal/protocol 下的生成代码、native protocol_gen.hpp 对齐。这里只放主控端
 * 实际用到的少量消息；严禁在这里发明新字段或改归一化口径。
 */
object Msg {
    // ---- MsgID（schema_rev 4，全局唯一；session 1..12 / signaling 101..112）----
    const val HELLO: Int = 1
    const val INPUT: Int = 6
    const val TEXT: Int = 12
    const val SIGNALING_REGISTER: Int = 101
    const val SIGNALING_LOOKUP: Int = 102
    const val SIGNALING_CONNECT: Int = 103
    const val SIGNALING_PING: Int = 106
    const val SIGNALING_ERROR: Int = 107
    const val SIGNALING_REGISTER_REPLY: Int = 108
    const val SIGNALING_LOOKUP_REPLY: Int = 109
    const val SIGNALING_CONNECT_REPLY: Int = 110
    const val SIGNALING_PING_REPLY: Int = 112

    // ---- InputKind wire 值（schema [enums].InputKind）----
    const val KIND_MOUSE_MOVE: String = "MouseMove"
    const val KIND_MOUSE_BUTTON: String = "MouseButton"
    const val KIND_MOUSE_WHEEL: String = "MouseWheel"
    const val KIND_KEY: String = "Key"
    const val KIND_RELEASE_ALL: String = "ReleaseAll"

    // ---- MouseButton wire 值（schema [enums].MouseButton）----
    const val BUTTON_NONE: String = "None"
    const val BUTTON_LEFT: String = "Left"
    const val BUTTON_RIGHT: String = "Right"
    const val BUTTON_MIDDLE: String = "Middle"
    const val BUTTON_X1: String = "X1"
    const val BUTTON_X2: String = "X2"

    /** 包一层 `{id, body}`，与 app.Envelope 一致（NDJSON 一行一条）。 */
    fun envelope(id: Int, body: Map<String, Any?>): String =
        Json.stringify(Json.obj("id" to id, "body" to body))

    /** 信令 ping：回显 nonce 用于确认「对端真的按协议回了」。 */
    fun ping(nonce: Long, sentAtMs: Long): String =
        envelope(
            SIGNALING_PING,
            Json.obj("nonce" to nonce, "sent_at_ms" to sentAtMs),
        )

    /** 凭配对码查被控端（一次性，10 分钟过期）。 */
    fun lookup(code: String, requesterAddr: String = ""): String =
        envelope(
            SIGNALING_LOOKUP,
            Json.obj("code" to code, "requester_addr" to requesterAddr),
        )

    /**
     * 申请/声明身份：向信令服务注册**本机**设备。
     *
     * 为什么主控端也要 register：服务端的 TOFU 判定是「connect 带 pub_key ⟹ 这条连接上
     * 已注册的公钥必须逐字节相同」（`server/signaling/internal/registry/peer.go`），
     * 未注册的请求方带公钥一律 `AUTH_FAILED`。不先注册，pub_key 就只能继续缺席。
     *
     * @param pubKey []byte 字段在线上是 **base64**（Go 的 `[]byte` 编码），装的是 DER SPKI；
     *   为 null 时不写该键——但 `register.pub_key` 在 schema 里是 required，服务端会拒绝，
     *   所以身份不可用时**根本不调用本函数**，而不是发一个假的公钥。
     */
    fun register(deviceId: String, pubKey: ByteArray? = null): String =
        envelope(SIGNALING_REGISTER, registerBody(deviceId, pubKey))

    /** 建会话，同时声明请求方公钥（可空；同 [register] 的 base64 口径）。 */
    fun connect(sessionId: String, deviceId: String, pubKey: ByteArray? = null): String {
        val body = LinkedHashMap<String, Any?>()
        body["session_id"] = sessionId
        body["device_id"] = deviceId
        if (pubKey != null) body["pub_key"] = Base64.encode(pubKey)
        return envelope(SIGNALING_CONNECT, body)
    }

    /** register 的线格式（public 以便单测直接断言键集合）。 */
    fun registerBody(deviceId: String, pubKey: ByteArray?): Map<String, Any?> {
        val body = LinkedHashMap<String, Any?>()
        body["device_id"] = deviceId
        if (pubKey != null) body["pub_key"] = Base64.encode(pubKey)
        return body
    }

    /**
     * 会话输入帧：`session.input` 走**裸 JSON**（无 {id,body} 信封），
     * 这与 native codec 的 EncodeInput/DecodeInput 逐字段对齐（见 protocol_codec_gen.hpp）。
     *
     * 第一版曾错误地用 envelope 包了一层 id/body——被控端 HandleJson 只看顶层 kind，
     * envelope 帧被丢弃，回环永远只有 release_all 兜底。本版修正为裸 JSON。
     *
     * 字段全集固定（与 EncodeInput 一致，缺字段会被对端 DecodeInput 拒收）：
     * kind / seq / x_norm / y_norm / x / y / dx / dy / button / down / wheel /
     * scan_code / modifiers / display_id。物理像素 x/y 按 schema DEPRECATED，恒写 0。
     *
     * @param kind InputKind wire 名；@param seq 单调序号；坐标 xNorm/yNorm 0..10000 来自 InputMapper。
     */
    fun inputFrame(
        seq: Long,
        kind: String,
        xNorm: Int = 0,
        yNorm: Int = 0,
        dx: Int = 0,
        dy: Int = 0,
        button: String = BUTTON_NONE,
        down: Boolean = false,
        wheel: Int = 0,
        scanCode: Int = 0,
        modifiers: Int = 0,
        displayId: Int = 0,
        directionHint: String? = null,
    ): String {
        val fields = linkedMapOf<String, Any?>(
            "kind" to kind,
            "seq" to seq,
        )
        if (directionHint != null) fields["direction_hint"] = directionHint
        fields.apply {
            this["x_norm"] = xNorm
            this["y_norm"] = yNorm
            this["x"] = 0
            this["y"] = 0
            this["dx"] = dx
            this["dy"] = dy
            this["button"] = button
            this["down"] = down
            this["wheel"] = wheel
            this["scan_code"] = scanCode
            this["modifiers"] = modifiers
            this["display_id"] = displayId
        }
        return Json.stringify(fields)
    }

    /** 绝对坐标 MouseMove（x_norm/y_norm 已归一化；button 语义为移动时不带按键，写 None）。 */
    fun mouseMove(seq: Long, point: NormalizedPoint): String =
        inputFrame(seq, KIND_MOUSE_MOVE, xNorm = point.x, yNorm = point.y, button = BUTTON_NONE)

    /** 鼠标按键按下/抬起；坐标随附当前指针位置；button 取 BUTTON_LEFT/RIGHT/MIDDLE/X1/X2。 */
    fun mouseButton(seq: Long, point: NormalizedPoint, button: String, down: Boolean): String =
        inputFrame(
            seq, KIND_MOUSE_BUTTON, xNorm = point.x, yNorm = point.y,
            button = button, down = down,
        )

    /** 滚轮：wheel 为 120 的整数倍（schema 口径）。 */
    fun mouseWheel(seq: Long, wheel: Int, point: NormalizedPoint? = null): String =
        inputFrame(
            seq, KIND_MOUSE_WHEEL,
            xNorm = point?.x ?: InputMapper.NORM_MIN,
            yNorm = point?.y ?: InputMapper.NORM_MIN,
            wheel = wheel,
        )

    /** 相对移动：dx/dy 为相对位移，绝对坐标字段写 0（InputMode.Relative 语义）。 */
    fun mouseRelative(seq: Long, dx: Int, dy: Int): String =
        inputFrame(seq, KIND_MOUSE_MOVE, dx = dx, dy = dy)

    /** 抬起/释放所有按键；x_norm/y_norm 仍按必填口径补齐 0。 */
    fun releaseAll(seq: Long): String = inputFrame(seq, KIND_RELEASE_ALL)

    /**
     * 按键按下/抬起（`session.input` kind=Key）。
     *
     * [scanCode] 是 PC/AT Set-1 扫描码，方向键等 E0 前缀键必须带 bit8（0x0100），
     * 漏掉会被注入成小键盘数字（见 ScanCodes）。
     */
    fun key(seq: Long, scanCode: Int, down: Boolean, modifiers: Int = 0): String =
        inputFrame(seq, KIND_KEY, scanCode = scanCode, down = down, modifiers = modifiers)

    /**
     * 文本注入（`session.text`，裸 JSON，与 `protocol_codec_gen.hpp` 的 EncodeText 对齐）。
     *
     * 为什么不复用 [inputFrame]：文本是**独立消息**（id=12），字段集完全不同，
     * 且 seq 与 session.input **各自独立编号**——共用一个序列会让文本把输入的 seq
     * 窗口推高，后续输入被判 stale 丢弃。
     *
     * @param replaceLen 从已注入文本末尾删除的 UTF-16 码元数（0=纯追加，输入法回改用）
     */
    fun text(seq: Long, text: String, replaceLen: Int = 0): String {
        val fields = linkedMapOf<String, Any?>(
            "text" to text,
            "seq" to seq,
        )
        // replace_len 是可选字段：只在非 0 时写，保持与「缺省=纯追加」一致的线上形态。
        if (replaceLen != 0) fields["replace_len"] = replaceLen
        return Json.stringify(fields)
    }

    /**
     * 兼容旧调用点：point 非空=MouseMove，为 null=ReleaseAll。
     * 新代码应直接用 mouseMove/mouseButton/mouseWheel/mouseRelative/releaseAll。
     */
    fun input(seq: Long, point: NormalizedPoint?): String =
        if (point == null) releaseAll(seq) else mouseMove(seq, point)
}

/** 解析入站信封（NDJSON 一行）。 */
data class Envelope(val id: Long, val body: Map<*, *>?) {
    companion object {
        fun parse(text: String): Envelope {
            val root = Json.parse(text) as? Map<*, *> ?: error("信封不是 JSON 对象")
            val id = root.long("id") ?: error("信封缺少 id")
            return Envelope(id, root.obj("body"))
        }
    }
}

/** 被控端候选（lookup_reply.candidates[]）。 */
data class Candidate(
    val addr: String,
    val port: Int,
    val proto: String,
    val kind: String,
    val priority: Long,
)

/** 已解析的服务端应答。 */
sealed class Reply {
    data class Ping(
        val nonce: Long,
        val sentAtMs: Long,
        val serverAtMs: Long,
    ) : Reply()

    data class Lookup(
        val deviceId: String,
        val candidates: List<Candidate>,
        val expiresAtMs: Long,
    ) : Reply()

    /** 注册应答：自己的 device_id + 一次性配对码（主控端注册后并不用它，但要对齐 wire）。 */
    data class Register(val deviceId: String, val pairCode: String) : Reply()

    /** 建会话应答。 */
    data class Connect(val sessionId: String, val deviceId: String) : Reply()

    data class Error(
        val code: String,
        val message: String,
        val retryAfterMs: Long,
    ) : Reply()

    data class Unknown(val id: Long) : Reply()

    companion object {
        fun parse(text: String): Reply {
            val env = Envelope.parse(text)
            val body = env.body ?: return Unknown(env.id)
            return when (env.id) {
                Msg.SIGNALING_PING_REPLY.toLong() -> Ping(
                    nonce = body.long("nonce") ?: 0L,
                    sentAtMs = body.long("sent_at_ms") ?: 0L,
                    serverAtMs = body.long("server_at_ms") ?: 0L,
                )

                Msg.SIGNALING_LOOKUP_REPLY.toLong() -> {
                    val device = body.obj("device")
                    Lookup(
                        deviceId = device?.str("device_id") ?: "",
                        candidates = body.objList("candidates").map { c ->
                            Candidate(
                                addr = c.str("addr") ?: "",
                                port = (c.long("port") ?: 0L).toInt(),
                                proto = c.str("proto") ?: "",
                                kind = c.str("kind") ?: "",
                                priority = c.long("priority") ?: 0L,
                            )
                        },
                        expiresAtMs = body.long("expires_at_ms") ?: 0L,
                    )
                }

                Msg.SIGNALING_REGISTER_REPLY.toLong() -> Register(
                    deviceId = body.str("device_id") ?: "",
                    pairCode = body.str("pair_code") ?: "",
                )

                Msg.SIGNALING_CONNECT_REPLY.toLong() -> Connect(
                    sessionId = body.str("session_id") ?: "",
                    deviceId = body.str("device_id") ?: "",
                )

                Msg.SIGNALING_ERROR.toLong() -> Error(
                    code = body.str("code") ?: "INTERNAL",
                    message = body.str("message") ?: "",
                    retryAfterMs = body.long("retry_after_ms") ?: 0L,
                )

                else -> Unknown(env.id)
            }
        }
    }
}
