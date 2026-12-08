package com.nycdesk.app.net

import java.util.Locale

/**
 * 服务端身份的落盘形态：SPKI SHA-256 的 64 位十六进制。
 *
 * 为什么单独一份：这个格式同时出现在端点配置（`pins` / `session_pins`）、服务器列表的每一条
 * 记录与两个输入框里。各写一份判定就必然出现「输入框收下、落盘时被丢」这种一半生效的中间态，
 * 而它的表现是握手时的 `TLS_PIN_MISMATCH` —— 用户只会以为自己填错了。
 *
 * 只做**格式**判定，不做任何信任判断：值对不对得由握手回答。
 */
object PinHex {

    const val LENGTH = 64

    /** 是不是一条 pin（大小写都收，落盘前用 [normalize] 折叠）。 */
    fun isPin(text: String): Boolean =
        text.length == LENGTH && text.all { it in '0'..'9' || it.lowercaseChar() in 'a'..'f' }

    /**
     * 输入框/配置文件里的一个值 → 落盘形态；空与纯空白 = 没有 pin（返回 null）。
     *
     * @throws IllegalArgumentException 有内容但不是 64 位 hex —— 文案直接给用户看，必须说清长什么样
     */
    fun normalize(text: String?): String? {
        val value = text?.trim().orEmpty()
        if (value.isEmpty()) return null
        require(isPin(value)) {
            "服务端 pin 必须是 $LENGTH 位十六进制（SPKI SHA-256），现在 ${value.length} 位"
        }
        return value.lowercase(Locale.US)
    }

    /** 读盘用：写坏的 pin 不该让整条记录消失，丢掉 pin 即可。 */
    fun normalizeOrNull(text: String?): String? {
        val value = text?.trim().orEmpty()
        return if (isPin(value)) value.lowercase(Locale.US) else null
    }
}
