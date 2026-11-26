package com.nycdesk.app.net

import android.util.Base64
import java.io.ByteArrayInputStream
import java.security.KeyStore
import java.security.MessageDigest
import java.security.cert.Certificate
import java.security.cert.CertificateException
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import javax.net.ssl.TrustManager
import javax.net.ssl.TrustManagerFactory
import javax.net.ssl.X509TrustManager

/**
 * 服务端身份校验：链校验（信任 devcert CA）+ SPKI SHA-256 pin（叶子证书）。
 *
 * pin 算法与 server/signaling/internal/secure.FingerprintSPKI 完全一致：
 * 对叶子证书的 SubjectPublicKeyInfo DER 做 SHA-256（不是对整张证书），
 * 值来自 cmd/devcert 输出的 64 位小写 hex。pin 不匹配一律 CertificateException，
 * 上层据此如实报错，**绝不跳过校验**。
 *
 * 不做主机名校验：这是按 IP 直连的内网 LAN 场景，devcert SAN 只有 127.0.0.1/localhost；
 * 而 pin 已经把身份绑定到具体公钥（比主机名更强），因此用 SSLSocket 直连时不启用
 * 主机名校验是安全的——不需要也不应该为了 SAN 去放宽 pin。
 */
object TlsPin {
    /** 现有 devcert 资产 server.pin（叶子 SPKI SHA-256）。真机联调默认；UI 可覆盖。 */
    const val DEFAULT_PIN_HEX: String =
        "7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"

    /** 现有 devcert 资产 ca.pem 的 base64 DER（去掉 PEM 头尾）。 */
    private val CA_DER_BASE64: String = listOf(
        "MIIBozCCAUigAwIBAgIRAJkuvemxjwP9q7C4RySe8IYwCgYIKoZIzj0EAwIwLzEU",
        "MBIGA1UEChMLTllDRGVzayBEZXYxFzAVBgNVBAMTDk5ZQ0Rlc2sgRGV2IENBMB4X",
        "DTI2MTEyMzA0MTY1NFoXDTM2MTEyMDA1MTY1NFowLzEUMBIGA1UEChMLTllDRGVz",
        "ayBEZXYxFzAVBgNVBAMTDk5ZQ0Rlc2sgRGV2IENBMFkwEwYHKoZIzj0CAQYIKoZI",
        "zj0DAQcDQgAEgaHxfDUCpenZpMt4fSUB9YUurpEfCJcRoDhtNAm2kYcR0ZYBMOnM",
        "9sc/8lY/HaSemip9NlNwNih3sdv1K3sV3aNFMEMwDgYDVR0PAQH/BAQDAgGGMBIG",
        "A1UdEwEB/wQIMAYBAf8CAQAwHQYDVR0OBBYEFHGdrOr0mEkU9XFfP9522TSca5rs",
        "MAoGCCqGSM49BAMCA0kAMEYCIQDrHcczI8FUPCMSzmI2wQjqBrPV2P5VRs7LJos3",
        "7DWRaQIhANNEp8d2Epdr2SfzH/mucDBlEPKFwRfbvBQw7hHHVgYo",
    ).joinToString("")

    /** 对 SPKI DER 做 SHA-256，返回 64 位小写 hex（可与 server.pin 直接比对）。 */
    fun spkiPin(subjectPublicKeyInfoDer: ByteArray): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(subjectPublicKeyInfoDer)
        val hex = StringBuilder(digest.size * 2)
        for (b in digest) {
            hex.append(Character.forDigit((b.toInt() ushr 4) and 0xF, 16))
            hex.append(Character.forDigit(b.toInt() and 0xF, 16))
        }
        return hex.toString()
    }

    /** 从证书链取叶子 SPKI pin（连接成功后用于 UI 展示实际校验值）。 */
    fun pinOf(chain: Array<out Certificate>?): String? =
        chain?.firstOrNull()?.publicKey?.encoded?.let { spkiPin(it) }

    /** 构造链校验 + pin 校验的 TrustManager。 */
    fun trustManagers(pinHex: String? = DEFAULT_PIN_HEX): Array<TrustManager> {
        val expected = normalizePin(pinHex)
        val ca = CertificateFactory.getInstance("X.509").generateCertificate(
            ByteArrayInputStream(Base64.decode(CA_DER_BASE64, Base64.DEFAULT)),
        ) as X509Certificate

        val keyStore = KeyStore.getInstance(KeyStore.getDefaultType()).apply {
            load(null, null)
            setCertificateEntry("nycdesk-dev-ca", ca)
        }
        val factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm())
        factory.init(keyStore)
        val delegate = factory.trustManagers.filterIsInstance<X509TrustManager>().first()
        return arrayOf(ChainAndPinTrustManager(delegate, expected))
    }

    /**
     * **仅 pin** 的 TrustManager：不校验证书链，只要求叶子 SPKI pin 与期望值逐字节相同。
     *
     * 为什么 P2P 会话通道不能复用 [trustManagers]：被控端的会话身份是**进程内一次性自签证书**
     * （或运维部署的 PFX），它不是 devcert CA 签的，链校验必然失败；而 pin 已经把身份绑到
     * 具体公钥上，比主机名/链更强。这与 native 客户端（`tls_schannel.cpp` 的
     * SCH_CRED_MANUAL_CRED_VALIDATION + 握手内 pin 比对）是同一条口径：
     * **不接受"跳过证书校验"，只接受"用 pin 取代链校验"**。
     */
    fun pinOnlyTrustManagers(pinHex: String): Array<TrustManager> {
        val expected = normalizePin(pinHex)
        return arrayOf(object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit
            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                val leaf = chain?.firstOrNull() ?: throw CertificateException("服务端未提供证书链")
                val actual = spkiPin(leaf.publicKey.encoded)
                if (!constantTimeEquals(actual, expected)) {
                    throw CertificateException("TLS_PIN_MISMATCH: 期望 $expected，实际 $actual")
                }
            }
        })
    }

    /** pin 比较用定长逐字节异或，避免早退带来的计时侧信道。 */
    private fun constantTimeEquals(a: String, b: String): Boolean {
        if (a.length != b.length) return false
        var diff = 0
        for (i in a.indices) diff = diff or (a[i].code xor b[i].code)
        return diff == 0
    }

    /** 校验 pin 输入：接受 64 位 hex（大小写不敏感）或 b64:前缀，统一成小写 hex 比较。 */
    fun normalizePin(raw: String?): String {
        val value = raw?.trim().orEmpty()
        require(value.length == 64 && value.all { it.isDigit() || it.lowercaseChar() in 'a'..'f' }) {
            "TLS pin 必须是 64 位 hex（devcert 的 server.pin）"
        }
        return value.lowercase()
    }

    private class ChainAndPinTrustManager(
        private val delegate: X509TrustManager,
        private val expectedPin: String,
    ) : X509TrustManager {
        override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit

        override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()

        override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
            // 第一道：CA 链校验 + 有效期（自签 devcert CA）
            delegate.checkServerTrusted(chain, authType)
            // 第二道：叶子 SPKI pin 固定（对端身份不被接受即 AUTH_FAILED）
            val leaf = chain?.firstOrNull() ?: throw CertificateException("服务端未提供证书链")
            val actual = spkiPin(leaf.publicKey.encoded)
            if (!constantTimeEquals(actual, expectedPin)) {
                throw CertificateException("TLS_PIN_MISMATCH: 期望 $expectedPin，实际 $actual")
            }
        }
    }
}
