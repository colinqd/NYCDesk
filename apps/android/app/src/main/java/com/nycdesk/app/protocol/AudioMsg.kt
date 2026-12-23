package com.nycdesk.app.protocol

/**
 * 麦克风族的入站/出站（schema_rev 24，NYCD-154）：`session.audio_list` / `audio_state`
 * 的解析与 `audio_start` / `audio_stop` 的构造。
 *
 * 为什么单独一个文件：与 [SessionControlAck] 同一条分工 —— [Msg] 只负责出站构造，
 * 这里负责入站解析。混在一起之后，任何一次出站字段改动都会被顺手改到解析路径上，
 * 而解析判错的症状是「状态永远停在未授权」，最难归因。
 *
 * 判别与 native `protocol_dispatch.hpp` 用**同一条**判据（这里订阅的是被控端发来的
 * 两条推送，所以只需要认这两条）：
 *   * audio_list  —— 有 `devices`（数值/列表字段生成器恒写出）；
 *   * audio_state —— 有 `sample_rate`（本协议里只属于它）。**不能用 audio_id 判**：
 *     设备未定时（denied / 无设备）被控端省略该键 —— 而那正是最该被用户看到的两条状态。
 */
object AudioMsg {
    const val STATE_STARTING = "Starting"
    const val STATE_STREAMING = "Streaming"
    const val STATE_STOPPED = "Stopped"
    const val STATE_DENIED = "Denied"
    const val STATE_ERROR = "Error"

    const val ERROR_NO_DEVICE = "AUDIO_NO_DEVICE"
    const val ERROR_BUSY = "AUDIO_BUSY"
    const val ERROR_DENIED = "AUDIO_DENIED"

    /** 默认码率（kbps）：与被控端 `media/audio.hpp` 的 kAudioDefaultKbps 同一个数。 */
    const val DEFAULT_KBPS = 64

    /**
     * `audio_state` 恒写出的四个数值字段（schema audio_state 的固定口径）：
     * 48 kHz / 单声道 / 128 kbps / AAC-LC 一帧 1024 采样 ≈ 21 ms。
     *
     * 为什么不能省：`sample_rate` 是整条消息的判别键（`audio_id` 在设备未定时会被省略），
     * 生成器的口径是**数值标量恒写出**，少一个键就会被 native 的 `IsAudioStateJson`
     * 与自家的 `parseState` 当成别的消息丢掉。
     */
    private const val STATE_SAMPLE_RATE = 48000
    private const val STATE_CHANNELS = 1
    private const val STATE_KBPS = 128
    private const val STATE_FRAME_MS = 21

    data class Device(val audioId: String, val name: String, val isDefault: Boolean)

    data class ListInfo(val allowed: Boolean, val devices: List<Device>)

    data class State(
        val state: String,
        val audioId: String,
        val errorCode: String,
        val message: String,
        val sampleRate: Int,
        val channels: Int,
        val kbps: Int,
        val frameMs: Int,
        val asc: ByteArray,
    ) {
        val streaming: Boolean get() = state == STATE_STREAMING
        val denied: Boolean get() = state == STATE_DENIED
        val failed: Boolean get() = state == STATE_ERROR

        // data class 里带 ByteArray 必须自己写 equals/hashCode，否则 `==` 退化成引用比较，
        // 而用例里正是用 == 比较两份状态。
        override fun equals(other: Any?): Boolean {
            if (this === other) return true
            if (other !is State) return false
            return state == other.state &&
                audioId == other.audioId &&
                errorCode == other.errorCode &&
                message == other.message &&
                sampleRate == other.sampleRate &&
                channels == other.channels &&
                kbps == other.kbps &&
                frameMs == other.frameMs &&
                asc.contentEquals(other.asc)
        }

        override fun hashCode(): Int {
            var result = state.hashCode()
            result = 31 * result + audioId.hashCode()
            result = 31 * result + errorCode.hashCode()
            result = 31 * result + sampleRate
            result = 31 * result + channels
            result = 31 * result + kbps
            result = 31 * result + frameMs
            result = 31 * result + asc.contentHashCode()
            return result
        }
    }

    /** 出站：`session.audio_start`（裸 JSON）。[audioId] 为空 = 系统默认设备。 */
    fun start(audioId: String = "", kbps: Int = DEFAULT_KBPS): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "audio_id" to audioId,
                "kbps" to kbps,
            ),
        )

    /**
     * 出站：`session.audio_stop`（裸 JSON）。[audioId] 必填非空（被控端按它认这条消息）。
     * 原因字段必须叫 `detail`，**不能**叫 reason —— 叫 reason 的停流消息会被对端当成 BYE。
     */
    fun stop(audioId: String, detail: String = ""): String =
        Json.stringify(
            linkedMapOf<String, Any?>(
                "audio_id" to audioId,
                "detail" to detail,
            ),
        )

    /**
     * 出站：`session.audio_state`（裸 JSON）。被控端方向的 Stopped / Denied / Error 都走这里。
     *
     * 字段顺序与生成器的 `EncodeAudioState` 对齐：字符串空则省略，四个数值标量一定写出。
     * 当前被控端方向不发 Streaming（本端没有 AAC 编码器），所以没有 `asc` 参数。
     */
    fun state(
        state: String,
        audioId: String = "",
        errorCode: String = "",
        message: String = "",
    ): String {
        val fields = ArrayList<Pair<String, Any?>>(8)
        fields += "state" to state
        if (audioId.isNotEmpty()) fields += "audio_id" to audioId
        if (errorCode.isNotEmpty()) fields += "error_code" to errorCode
        if (message.isNotEmpty()) fields += "message" to message
        fields += "sample_rate" to STATE_SAMPLE_RATE
        fields += "channels" to STATE_CHANNELS
        fields += "kbps" to STATE_KBPS
        fields += "frame_ms" to STATE_FRAME_MS
        return Json.stringify(linkedMapOf(*fields.toTypedArray()))
    }

    /** 解析 `audio_list`；不是这条消息返回 null。 */
    fun parseList(text: String): ListInfo? {
        val root = parseObject(text) ?: return null
        val devices = root["devices"] as? List<*> ?: return null
        val allowed = root["allowed"] as? Boolean ?: false
        val out = ArrayList<Device>(devices.size)
        for (entry in devices) {
            val device = entry as? Map<*, *> ?: continue
            val id = device["audio_id"] as? String ?: continue
            out.add(
                Device(
                    audioId = id,
                    name = device["name"] as? String ?: "",
                    isDefault = device["is_default"] as? Boolean ?: false,
                ),
            )
        }
        return ListInfo(allowed, out)
    }

    /** 解析 `audio_state`（文本入口）；判据在 [parseState] 的 Map 版本里，只有一份。 */
    fun parseState(text: String): State? = parseObject(text)?.let { parseState(it) }

    /**
     * 解析 `audio_state`（已解好的 Map）。[RemoteControlInbound] 走这个入口，因为它已经把
     * 会话帧解成 Map 了 —— 再把文本拼回去解第二遍，等于同一帧被解析两次，两份判据迟早分叉。
     */
    fun parseState(root: Map<*, *>): State? {
        // 判别键：sample_rate（见文件头）。缺它就不是 audio_state —— 宁可不认，
        // 也不要把 camera_state / lock_state 当成音频状态。
        val sampleRate = (root["sample_rate"] as? Number)?.toInt() ?: return null
        val state = root["state"] as? String ?: return null
        return State(
            state = state,
            audioId = root["audio_id"] as? String ?: "",
            errorCode = root["error_code"] as? String ?: "",
            message = root["message"] as? String ?: "",
            sampleRate = sampleRate,
            channels = (root["channels"] as? Number)?.toInt() ?: 0,
            kbps = (root["kbps"] as? Number)?.toInt() ?: 0,
            frameMs = (root["frame_ms"] as? Number)?.toInt() ?: 0,
            asc = Base64.decode(root["asc"] as? String ?: ""),
        )
    }

    private fun parseObject(text: String): Map<*, *>? {
        val value = try {
            Json.parse(text)
        } catch (_: Exception) {
            return null
        }
        return value as? Map<*, *>
    }
}
