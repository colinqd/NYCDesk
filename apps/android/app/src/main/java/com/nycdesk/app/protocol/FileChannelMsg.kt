package com.nycdesk.app.protocol

/**
 * 独立文件通道的四条消息（schema_rev 33，id 59..64）：`protocol/schema/protocol.toml`
 * 的 `[session.file_channel]` 起那一段是唯一事实源。
 *
 * 为什么单独一个文件：这四条里有三条**只在这条连接上**出现（hello / ready / 任务状态与控制），
 * 而 `file_offer` 一族在两条路径上都会出现。混进 [FileMsg] 会让"这条消息该走哪条连接"
 * 变成读代码才能回答的问题 —— 而走错连接的后果是静默的：对端认不出来，直接忽略。
 *
 * 判别与 native `protocol_dispatch.hpp` 逐条对齐：
 *   - `file_channel`        —— `expires_ms`（本族唯一）
 *   - `file_channel_hello`  —— `token`（文件通道上唯一带 token 的消息）
 *   - `file_channel_ready`  —— `max_tasks`（本族唯一）
 *   - `file_task_status`    —— `rate_bps`
 *   - `file_task_control`   —— `action`
 */
object FileChannelMsg {
    const val FILE_CHANNEL: Int = 59
    const val FILE_CHANNEL_HELLO: Int = 60
    const val FILE_CHANNEL_READY: Int = 61
    const val FILE_RESUME: Int = 62
    const val FILE_TASK_STATUS: Int = 63
    const val FILE_TASK_CONTROL: Int = 64

    /** 文件通道协议版本。与 schema_rev 无关：它只描述**这条连接上**的消息集。 */
    const val VERSION: Int = 1

    /**
     * 被控端公布的文件通道。
     *
     * [available] 为 false 是**如实降级**而不是失败：文件端口绑不上时主控端退回会话内
     * 文件族，功能仍然可用（只是与画面共用一条链路）。
     */
    data class Announce(
        val available: Boolean,
        val port: Int,
        val token: String,
        val expiresMs: Long,
        val maxTasks: Int,
        val maxBytes: Long,
        val reason: String,
    )

    /**
     * 令牌校验结果。[ok] 为 false 时被控端随即断链。
     *
     * 这条消息**没有**宿主身份证明字段：文件通道整族只有一次性令牌，没有 SRP、没有
     * 会话密钥绑定。所以空 pin 的会话（`TlsUnpinned`，身份只由会话通道的 SRP 认）不拨
     * 这条通道，退回会话内文件族 —— 见 [com.nycdesk.app.net.FileChannelTransport]。
     */
    data class Ready(
        val ok: Boolean,
        val maxTasks: Int,
        val maxBytes: Long,
        val errorCode: String,
        val message: String,
    )

    /** 一条任务的实时状态（对端推来的，只用于显示）。 */
    data class TaskStatus(
        val transferId: String,
        val name: String,
        val transferred: Long,
        val total: Long,
        val rateBps: Long,
        val state: String,
        val errorCode: String,
    )

    /** 暂停/继续。取消仍走 rev 21 的 `file_cancel`。 */
    enum class Action(val wire: String) {
        // wire 值照抄 schema 的 [enums].FileTaskAction = ["Pause", "Resume"]：大小写是
        // 协议事实，不是风格 —— 写成小写对端会当成不认识的动作，暂停按钮静默失效。
        PAUSE("Pause"),
        RESUME("Resume"),
    }

    fun hello(token: String): String =
        Json.stringify(
            Json.obj(
                "token" to token,
                "version" to VERSION,
            ),
        )

    fun control(transferId: String, action: Action): String =
        Json.stringify(
            Json.obj(
                "transfer_id" to transferId,
                "action" to action.wire,
            ),
        )

    /**
     * 断链后按任务 ID 续传：发送端说出自己认为的偏移。
     *
     * 这只是**请求**：只有接收端知道 `.part` 有多长，两者不一致时以它回的
     * `file_accept.resume_from` 为准（与 rev 21 同一口径）。
     */
    fun resume(transferId: String, offset: Long): String =
        Json.stringify(
            Json.obj(
                "transfer_id" to transferId,
                "offset" to offset.coerceAtLeast(0L),
            ),
        )

    fun parseAnnounce(body: Map<*, *>): Announce? {
        val available = body["available"] as? Boolean ?: return null
        return Announce(
            available = available,
            port = (body["port"] as? Number)?.toInt() ?: 0,
            token = body["token"] as? String ?: "",
            expiresMs = (body["expires_ms"] as? Number)?.toLong() ?: 0L,
            maxTasks = (body["max_tasks"] as? Number)?.toInt() ?: 0,
            maxBytes = (body["max_bytes"] as? Number)?.toLong() ?: 0L,
            reason = body["reason"] as? String ?: "",
        )
    }

    fun parseReady(body: Map<*, *>): Ready? {
        val ok = body["ok"] as? Boolean ?: return null
        return Ready(
            ok = ok,
            maxTasks = (body["max_tasks"] as? Number)?.toInt() ?: 0,
            maxBytes = (body["max_bytes"] as? Number)?.toLong() ?: 0L,
            errorCode = body["error_code"] as? String ?: "",
            message = body["message"] as? String ?: "",
        )
    }

    fun parseTaskStatus(body: Map<*, *>): TaskStatus? {
        val id = body["transfer_id"] as? String ?: return null
        // 空 id 不可寻址（暂停/取消都按 id 找），建出来只会是一条永远动不了的幽灵任务。
        if (id.isEmpty()) return null
        return TaskStatus(
            transferId = id,
            name = body["name"] as? String ?: "",
            transferred = (body["transferred"] as? Number)?.toLong() ?: 0L,
            total = (body["total"] as? Number)?.toLong() ?: 0L,
            rateBps = (body["rate_bps"] as? Number)?.toLong() ?: 0L,
            state = body["state"] as? String ?: "",
            errorCode = body["error_code"] as? String ?: "",
        )
    }

    /** 判别：这条 JSON 是不是本族的哪一条。返回 null = 不是。 */
    fun classify(body: Map<*, *>): Int? = when {
        body.containsKey("expires_ms") -> FILE_CHANNEL
        body.containsKey("token") -> FILE_CHANNEL_HELLO
        body.containsKey("max_tasks") -> FILE_CHANNEL_READY
        body.containsKey("rate_bps") -> FILE_TASK_STATUS
        body.containsKey("action") -> FILE_TASK_CONTROL
        else -> null
    }
}
