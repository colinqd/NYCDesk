package com.nycdesk.server.core

import java.io.ByteArrayInputStream
import java.io.File
import java.math.BigInteger
import java.security.MessageDigest
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate

/**
 * 服务器身份指纹（pin）的计算。
 *
 * 算法必须与客户端逐字节一致，否则手机端显示的那串数字填进客户端只会得到 `TLS_PIN_MISMATCH`：
 * - 客户端：`apps/android/.../net/TlsPin.kt` 的 `spkiPin`，以及 Go 侧
 *   `server/signaling/internal/secure.FingerprintSPKI`；
 * - 口径：对证书的 **SubjectPublicKeyInfo DER** 求 SHA-256（**不是**对整张证书），
 *   输出 64 位**小写** hex。
 *
 * 钉的对象是**签发叶子的 CA**（D-053），不是叶子：叶子续期换私钥时 CA 不变，客户端不必重配。
 * 本 App 生成的 `ca.pem` 就是那张 CA，所以「显示 ca.pem 的 SPKI 指纹」就是客户端要钉的值。
 */
object CertificatePins {
    const val HEX_LENGTH = 64

    /** 与 TlsPin.spkiPin 同一口径：SHA-256 → 64 位小写 hex（前导零补齐）。 */
    fun spkiSha256Hex(subjectPublicKeyInfoDer: ByteArray): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(subjectPublicKeyInfoDer)
        return BigInteger(1, digest).toString(16).padStart(HEX_LENGTH, '0')
    }

    fun pinOf(certificate: X509Certificate): String = spkiSha256Hex(certificate.publicKey.encoded)

    /** 取 PEM 里的第一张证书（`ca.pem` 只有一张；`server.pem` 是叶子+CA，第一张是叶子）。 */
    fun pinOfPem(pem: String): String? = runCatching {
        val factory = CertificateFactory.getInstance("X.509")
        val certificate = factory.generateCertificate(ByteArrayInputStream(pem.toByteArray(Charsets.US_ASCII)))
        pinOf(certificate as X509Certificate)
    }.getOrNull()

    fun pinOfFile(file: File): String? =
        if (!file.isFile) null else runCatching { pinOfPem(file.readText()) }.getOrNull()

    /**
     * 规范化一条 pin：小写、64 位 hex。非法返回 null。
     *
     * 长度必须是 64、字符必须全是十六进制；**接受大写**并转成小写：用户从别处粘贴回来的
     * pin 常常是大写（openssl 的某些输出），而 pin 本身是十六进制，大小写不该成为失败原因。
     */
    fun normalizePin(text: String): String? {
        val trimmed = text.trim()
        if (trimmed.length != HEX_LENGTH) {
            return null
        }
        if (!trimmed.all { it.isDigit() || it in 'a'..'f' || it in 'A'..'F' }) {
            return null
        }
        return trimmed.lowercase()
    }
}
