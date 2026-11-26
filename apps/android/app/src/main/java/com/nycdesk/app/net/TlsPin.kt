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
 * 服务端身份校验：链校验（信任 devcert CA）+ SPKI SHA-256 pin（**签发 CA**）。
 *
 * pin 算法与 server/signaling/internal/secure.FingerprintSPKI 完全一致：
 * 对证书的 SubjectPublicKeyInfo DER 做 SHA-256（不是对整张证书），
 * 值来自 cmd/devcert / tools/pki 输出的 64 位小写 hex。pin 不匹配一律 CertificateException，
 * 上层据此如实报错，**绝不跳过校验**。
 *
 * 固定的对象是**签发叶子的中间 CA**（三端口径一致，D-053）：
 * 叶子 90 天换一次私钥，钉叶子意味着每次续期都要把所有客户端重新配一遍 pin；
 * 钉中间 CA 之后续期对客户端零动作，且叶子私钥泄露时 pin 仍然有效。
 * 要求服务端把中间 CA 随叶子一起发出来：链上只有叶子时报 `TLS_CHAIN_INCOMPLETE`，
 * **不退回**去比叶子——退回去会让"一半客户端钉叶子、一半钉中间"的混用状态活下来。
 *
 * 会话通道（[pinOnlyTrustManagers]）是另一套口径：被控端的身份是进程内一次性自签证书，
 * 没有中间 CA 可钉，那里仍然比叶子。
 *
 * 不做主机名校验：这是按 IP 直连的内网 LAN 场景，devcert SAN 只有 127.0.0.1/localhost；
 * 而 pin 已经把身份绑定到具体公钥（比主机名更强），因此用 SSLSocket 直连时不启用
 * 主机名校验是安全的——不需要也不应该为了 SAN 去放宽 pin。
 */
object TlsPin {
    /**
     * 信令服务器**中间 CA** 的 SPKI SHA-256（现役部署值，与 `ca.pem` 推导出的 `issuer.pin` 一致）。
     * 真机联调默认；UI / endpoint.json 可覆盖。
     */
    const val DEFAULT_PIN_HEX: String =
        "c4086715c4d1ebb1570bc104892f94b8ba0fddd517b9b2655186a94ab303b559"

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

    /** 从证书链取**签发 CA** 的 SPKI pin（信令连接成功后用于 UI 展示实际校验值）。 */
    fun issuerPinOf(chain: Array<out Certificate>?): String? =
        runCatching { issuerOf(chain).publicKey.encoded }.getOrNull()?.let { spkiPin(it) }

    /** 从证书链取叶子 SPKI pin（会话通道/自签身份用；叶子的身份本来就在链首）。 */
    fun pinOf(chain: Array<out Certificate>?): String? =
        chain?.firstOrNull()?.publicKey?.encoded?.let { spkiPin(it) }

    /**
     * 从对端**实际出示**的链里找出签发叶子的那张 CA。
     *
     * 链不足两张就报 `TLS_CHAIN_INCOMPLETE`（不是 pin 不匹配）：前者是"服务端换了 pin 口径
     * 但证书文件没带链"，后者是"连到了别的服务端"，处置动作完全不同。
     * 找不到签发者同样报链不完整——绝不退化成比对叶子。
     */
    internal fun issuerOf(chain: Array<out Certificate>?): X509Certificate {
        val certificates = chain ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链")
        if (certificates.size < 2) {
            val leaf = certificates.firstOrNull() as? X509Certificate
            throw CertificateException(
                "TLS_CHAIN_INCOMPLETE: 服务端只发了叶子证书（${leaf?.subjectDN ?: "?"}），" +
                    "钉中间 CA 需要它随链一起发出来",
            )
        }
        val leaf = certificates[0] as? X509Certificate
            ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 链首不是 X.509 证书")
        for (index in 1 until certificates.size) {
            val candidate = certificates[index] as? X509Certificate ?: continue
            // basicConstraints >= 0 表示这是 CA（-1 = 不是 CA）。再用"能不能验出叶子的签名"
            // 确认它确实是签发者：链上可能压着别的东西（例如交叉签名）。
            if (candidate.basicConstraints < 0) continue
            val issued = runCatching { leaf.verify(candidate.publicKey) }.isSuccess
            if (issued) return candidate
        }
        throw CertificateException(
            "TLS_CHAIN_INCOMPLETE: 链上 ${certificates.size} 张证书没有一张签发 ${leaf.subjectDN}",
        )
    }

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
            // 第二道：**中间 CA** 的 SPKI pin 固定（对端身份不被接受即 AUTH_FAILED）。
            // 链里没有中间 CA 时 issuerOf 抛 TLS_CHAIN_INCOMPLETE —— 不退回比叶子。
            val issuer = issuerOf(chain)
            val actual = spkiPin(issuer.publicKey.encoded)
            if (!constantTimeEquals(actual, expectedPin)) {
                throw CertificateException("TLS_PIN_MISMATCH: 期望 $expectedPin，实际 $actual")
            }
        }
    }
}
