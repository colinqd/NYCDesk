package com.nycdesk.server.core

import java.io.File

/**
 * 中继票据密钥（HMAC-SHA256 的密钥）。
 *
 * 两件事必须同时成立，否则客户端「拿到了票、连上就被踢」：
 * 1. 中继（`-secret-file`）与信令（环境变量 `NYCDESK_RELAY_SECRET`）用**同一把**；
 * 2. 密钥不被日志/界面打印（Go 侧只打 `secret_fp=` 前 4 字节）。
 *
 * 格式取 64 位小写 hex（`relaytoken.ParseSecret` 的第一种形态），与运维文档里
 * `openssl rand -hex 32` 完全一致 —— 这样手机端生成的密钥与生产服务器上的密钥形态相同，
 * 迁移或对照排查时不会因为格式不同而多绕一圈。
 */
object RelaySecret {
    /** 32 字节 → 64 位 hex（`relaytoken.MinSecretBytes` 的下限正好是 32）。 */
    const val HEX_LENGTH = 64

    fun isValid(text: String): Boolean {
        val trimmed = text.trim()
        return trimmed.length == HEX_LENGTH && trimmed.all { it.isDigit() || it in 'a'..'f' || it in 'A'..'F' }
    }

    /**
     * 首次启动生成，之后复用。**绝不重新生成已存在的密钥**：那会让所有已签发的票作废，
     * 表现为正在会话的两端突然都连不上，而重启一下「又好了」（新票用新密钥）。
     */
    fun ensure(file: File, randomHex: () -> String = ::randomSecretHex): String {
        val existing = runCatching { if (file.isFile) file.readText().trim() else "" }.getOrNull().orEmpty()
        if (isValid(existing)) {
            return existing.lowercase()
        }
        val fresh = randomHex()
        require(isValid(fresh)) { "生成的密钥不是 64 位 hex" }
        file.parentFile?.mkdirs()
        file.writeText(fresh.lowercase() + "\n")
        return fresh.lowercase()
    }

    fun randomSecretHex(): String {
        val bytes = ByteArray(HEX_LENGTH / 2)
        java.security.SecureRandom().nextBytes(bytes)
        // 用 Locale.ROOT：某些地区的默认 locale 会把数字格式成非 ASCII 形式，
        // 那串密钥喂给 ParseSecret 就不再是 64 位 hex。
        return bytes.joinToString(separator = "") { String.format(java.util.Locale.ROOT, "%02x", it.toInt() and 0xFF) }
    }
}
