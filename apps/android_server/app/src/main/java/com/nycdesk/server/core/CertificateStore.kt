package com.nycdesk.server.core

/**
 * 证书的生成与复用。
 *
 * 为什么「复用」是硬要求：客户端钉的是这张 CA 的 SPKI 指纹，换一张证书 = 所有客户端都
 * 报 `TLS_PIN_MISMATCH`，而用户看到的只是「连不上」。所以只有在**证书文件缺失/损坏**时
 * 才生成新的；`server.pin` 丢了就按 `ca.pem` 重算，绝不因为「pin 文件不在」而换身份。
 *
 * 生成动作本身交给 Go（`cmd/devcert` → `internal/secure/devcert`）：证书链形状
 * （CA 带 IsCA/KeyUsageCertSign、叶子 SAN、链里先叶子后 CA）由服务端那份代码定义，
 * 在这里重写一遍等于给客户端钉的东西再发明一套口径。
 */
class CertificateStore(
    private val paths: ServerPaths,
    private val generate: (List<String>) -> String?,
) {
    sealed class Result {
        /** [generated] = 这一次是否新建了证书（新建意味着指纹会变，要提醒用户重新配置客户端）。 */
        data class Ok(val pin: String, val generated: Boolean, val note: String? = null) : Result()

        data class Error(val message: String) : Result()
    }

    fun ensure(hosts: List<String>): Result {
        val missing = paths.identityFiles().filter { !it.isFile || it.length() == 0L }
        if (missing.isNotEmpty()) {
            val failure = generate(hosts)
            if (failure != null) {
                return Result.Error("生成服务器证书失败：$failure")
            }
            val pin = readOrRecomputePin()
                ?: return Result.Error("证书已生成，但读不出指纹（ca.pem 无法解析）：删除 App 数据后重试")
            return Result.Ok(pin, generated = true)
        }
        val stored = readPin()
        if (stored != null) {
            return Result.Ok(stored, generated = false)
        }
        val recomputed = CertificatePins.pinOfFile(paths.caPem)
            ?: return Result.Error("ca.pem 无法解析，服务器身份文件已损坏：删除 App 数据后重启会生成新证书（客户端要重新填指纹）")
        paths.pinFile.writeText(recomputed + "\n")
        return Result.Ok(
            recomputed,
            generated = false,
            note = "server.pin 缺失或不合法，已按 ca.pem 重算（指纹未变）",
        )
    }

    /** 当前指纹（不触发生成）。 */
    fun currentPin(): String? = readPin() ?: CertificatePins.pinOfFile(paths.caPem)

    private fun readPin(): String? {
        val text = runCatching { if (paths.pinFile.isFile) paths.pinFile.readText() else "" }.getOrNull()
            ?: return null
        return CertificatePins.normalizePin(text)
    }

    private fun readOrRecomputePin(): String? {
        readPin()?.let { return it }
        val recomputed = CertificatePins.pinOfFile(paths.caPem) ?: return null
        paths.pinFile.writeText(recomputed + "\n")
        return recomputed
    }
}
