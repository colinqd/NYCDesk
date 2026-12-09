package com.nycdesk.app.net.host

import java.io.ByteArrayOutputStream
import java.math.BigInteger
import java.security.KeyPair
import java.security.MessageDigest
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.Signature
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone

/**
 * 被控端会话证书（自签）与它的身份。
 *
 * 为什么自己写 DER：Android 没有证书构建 API，而"从网上下载一个 BouncyCastle"违反本批
 * 不新增依赖的约束。需要的只是 X.509 v3 的一个最小子集（TBS + 签名），一百多行 DER 编码
 * 比一份新依赖可控得多。签名本身仍然走 JCA（`SHA256withRSA` / `SHA256withECDSA`），
 * 不手写任何密码学。
 *
 * 关键判据（NYCD-124 的教训）：**自签名的有效性必须单独证明**。主控端的 TOFU 判定里
 * `leaf.subjectDN == leaf.issuerDN && leaf.verify(leaf.publicKey)` 是必经之路，
 * 所以这里的测试既要有"能验过"，也要有"改一个签名字节就验不过"——只有前者的话，
 * 一个把签名字段原样填进去的实现同样会绿。
 */
data class HostIdentity(
    val privateKey: PrivateKey,
    val certificateDer: ByteArray,
    /** SPKI（DER）的 SHA-256，小写 hex：与 `TlsPin.spkiPin` 同一口径，主控端 pin 的就是它。 */
    val fingerprintHex: String,
) {

    val certificate: X509Certificate by lazy {
        CertificateFactory.getInstance("X.509")
            .generateCertificate(certificateDer.inputStream()) as X509Certificate
    }

    companion object {
        /** 从私钥与证书 DER 装配；指纹从**证书里的公钥**算（不是从另一份 key 猜）。 */
        fun of(privateKey: PrivateKey, certificateDer: ByteArray): HostIdentity {
            val certificate = CertificateFactory.getInstance("X.509")
                .generateCertificate(certificateDer.inputStream()) as X509Certificate
            return HostIdentity(
                privateKey = privateKey,
                certificateDer = certificateDer,
                fingerprintHex = fingerprintOf(certificate),
            )
        }

        fun fingerprintOf(certificate: X509Certificate): String =
            hex(MessageDigest.getInstance("SHA-256").digest(certificate.publicKey.encoded))

        fun hex(bytes: ByteArray): String {
            val out = StringBuilder(bytes.size * 2)
            for (byte in bytes) {
                val value = byte.toInt() and 0xFF
                out.append(HEX[value ushr 4]).append(HEX[value and 0x0F])
            }
            return out.toString()
        }

        private const val HEX = "0123456789abcdef"
    }
}

/** 证书/私钥的持久化与生成入口；Android 实现用 Keystore，JVM 测试用内存密钥对。 */
interface HostIdentityStore {
    fun loadOrCreate(): HostIdentity
}

/**
 * 生成一张自签证书（DER）。
 *
 * @param keyPair 密钥对；支持 RSA 与 EC P-256（算法由公钥决定）。
 * @param subject `CN=...` 里的 CN 值。主体与签发者写成同一个 DN——主控端的 TOFU 判定
 *   要求 `subjectDN == issuerDN`，否则会被当成"只发了叶子、没发中间 CA"。
 */
object HostCertificate {

    fun selfSign(
        keyPair: KeyPair,
        subject: String = "NYCDesk Android Host",
        nowMs: Long = System.currentTimeMillis(),
        validityDays: Int = 3650,
    ): ByteArray {
        val publicKeyInfo = keyPair.public.encoded // SPKI DER，直接嵌进证书
        val signatureAlgorithm = algorithmForKey(keyPair.private.algorithm)
        val serial = positiveSerial()

        val name = derName(subject)
        val validity = derSequence(
            derUtcTime(nowMs),
            derUtcTime(nowMs + validityDays * 24L * 60L * 60L * 1000L),
        )
        val extensions = derExplicit(
            3,
            derSequence(
                extension(BASIC_CONSTRAINTS_OID, critical = true, value = derSequence(derBoolean(true))),
                extension(
                    KEY_USAGE_OID,
                    critical = true,
                    value = derBitString(keyUsageBits(keyPair.private.algorithm)),
                ),
                extension(
                    EXT_KEY_USAGE_OID,
                    critical = false,
                    value = derSequence(derOid(SERVER_AUTH_OID)),
                ),
            ),
        )
        val tbs = derSequence(
            derExplicit(0, derInteger(BigInteger.valueOf(2))),
            derInteger(serial),
            signatureAlgorithm,
            name,
            validity,
            name,
            publicKeyInfo,
            extensions,
        )
        val signer = Signature.getInstance(signatureName(keyPair.private.algorithm))
        signer.initSign(keyPair.private)
        signer.update(tbs)
        val signature = signer.sign()
        return derSequence(tbs, signatureAlgorithm, derBitString(signature))
    }

    private fun algorithmForKey(algorithm: String): ByteArray = when (algorithm.uppercase(Locale.ROOT)) {
        "RSA" -> derSequence(derOid(RSA_SHA256_OID), derNull())
        "EC", "ECDSA" -> derSequence(derOid(ECDSA_SHA256_OID))
        else -> error("不支持的密钥算法：$algorithm（只支持 RSA / EC）")
    }

    private fun signatureName(algorithm: String): String = when (algorithm.uppercase(Locale.ROOT)) {
        "RSA" -> "SHA256withRSA"
        "EC", "ECDSA" -> "SHA256withECDSA"
        else -> error("不支持的密钥算法：$algorithm")
    }

    /** digitalSignature 必置；RSA 再加 keyEncipherment（TLS 1.2 兼容），EC 只有签名用途。 */
    private fun keyUsageBits(algorithm: String): IntArray =
        if (algorithm.uppercase(Locale.ROOT) == "RSA") {
            // bit0 + bit2 → 0b1010_0000，末尾 5 位未使用
            intArrayOf(0x05, 0xA0)
        } else {
            // bit0 → 0b1000_0000，末尾 7 位未使用
            intArrayOf(0x07, 0x80)
        }

    private fun positiveSerial(): BigInteger {
        val raw = ByteArray(16).also { SecureRandom().nextBytes(it) }
        raw[0] = (raw[0].toInt() and 0x7F).toByte()
        val value = BigInteger(1, raw)
        return if (value == BigInteger.ZERO) BigInteger.ONE else value
    }

    // ---------------- DER 基础编码 ----------------

    private fun derSequence(vararg parts: ByteArray): ByteArray = tlv(0x30, concat(parts))

    private fun derSet(vararg parts: ByteArray): ByteArray = tlv(0x31, concat(parts))

    private fun derExplicit(tag: Int, content: ByteArray): ByteArray = tlv(0xA0 or tag, content)

    private fun derNull(): ByteArray = tlv(0x05, ByteArray(0))

    private fun derBoolean(value: Boolean): ByteArray = tlv(0x01, byteArrayOf(if (value) 0xFF.toByte() else 0x00))

    private fun derInteger(value: BigInteger): ByteArray = tlv(0x02, value.toByteArray())

    private fun derUtf8(value: String): ByteArray = tlv(0x0C, value.toByteArray(Charsets.UTF_8))

    private fun derUtcTime(epochMs: Long): ByteArray {
        val format = SimpleDateFormat("yyMMddHHmmss'Z'", Locale.US).apply {
            timeZone = TimeZone.getTimeZone("UTC")
        }
        return tlv(0x17, format.format(Date(epochMs)).toByteArray(Charsets.US_ASCII))
    }

    private fun derBitString(bytes: ByteArray): ByteArray =
        tlv(0x03, byteArrayOf(0x00) + bytes)

    /** BIT STRING 的载荷：第一个字节是"末尾未使用位数"。 */
    private fun derBitString(bits: IntArray): ByteArray = tlv(0x03, ByteArray(bits.size) { bits[it].toByte() })

    private fun derOctetString(bytes: ByteArray): ByteArray = tlv(0x04, bytes)

    private fun derName(commonName: String): ByteArray = derSequence(
        derSet(derSequence(derOid(COMMON_NAME_OID), derUtf8(commonName))),
    )

    private fun extension(oid: String, critical: Boolean, value: ByteArray): ByteArray {
        val parts = if (critical) {
            arrayOf(derOid(oid), derBoolean(true), derOctetString(value))
        } else {
            arrayOf(derOid(oid), derOctetString(value))
        }
        return derSequence(*parts)
    }

    private fun derOid(dotted: String): ByteArray {
        val parts = dotted.split('.').map { it.toInt() }
        require(parts.size >= 2) { "OID 至少要两段：$dotted" }
        val out = ByteArrayOutputStream()
        out.write(parts[0] * 40 + parts[1])
        for (index in 2 until parts.size) {
            var value = parts[index]
            val chunk = ByteArray(4)
            var count = 0
            do {
                chunk[count++] = (value and 0x7F).toByte()
                value = value ushr 7
            } while (value > 0)
            for (i in count - 1 downTo 0) {
                out.write(if (i == 0) chunk[i].toInt() else chunk[i].toInt() or 0x80)
            }
        }
        return tlv(0x06, out.toByteArray())
    }

    private fun tlv(tag: Int, content: ByteArray): ByteArray {
        val out = ByteArrayOutputStream(content.size + 6)
        out.write(tag)
        writeLength(out, content.size)
        out.write(content)
        return out.toByteArray()
    }

    private fun writeLength(out: ByteArrayOutputStream, length: Int) {
        if (length < 0x80) {
            out.write(length)
            return
        }
        var value = length
        val bytes = ByteArray(4)
        var count = 0
        while (value > 0) {
            bytes[count++] = (value and 0xFF).toByte()
            value = value ushr 8
        }
        out.write(0x80 or count)
        for (i in count - 1 downTo 0) out.write(bytes[i].toInt())
    }

    private fun concat(parts: Array<out ByteArray>): ByteArray {
        val out = ByteArrayOutputStream(parts.sumOf { it.size })
        parts.forEach { out.write(it) }
        return out.toByteArray()
    }

    private const val COMMON_NAME_OID = "2.5.4.3"
    private const val BASIC_CONSTRAINTS_OID = "2.5.29.19"
    private const val KEY_USAGE_OID = "2.5.29.15"
    private const val EXT_KEY_USAGE_OID = "2.5.29.37"
    private const val SERVER_AUTH_OID = "1.3.6.1.5.5.7.3.1"
    private const val RSA_SHA256_OID = "1.2.840.113549.1.1.11"
    private const val ECDSA_SHA256_OID = "1.2.840.10045.4.3.2"
}
