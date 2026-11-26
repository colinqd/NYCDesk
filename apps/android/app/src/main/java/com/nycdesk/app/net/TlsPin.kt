package com.nycdesk.app.net

import java.security.MessageDigest
import java.security.cert.Certificate
import java.security.cert.CertificateException
import java.security.cert.CertificateExpiredException
import java.security.cert.CertificateNotYetValidException
import java.security.cert.X509Certificate
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager

/**
 * 服务端身份校验：**pin 就是信任锚**（钉签发叶子的中间 CA 的 SPKI SHA-256）。
 *
 * pin 算法与 server/signaling/internal/secure.FingerprintSPKI 完全一致：
 * 对证书的 SubjectPublicKeyInfo DER 做 SHA-256（不是对整张证书），
 * 值来自验签通过的 manifest（`docs/pin-manifest.md`）或 cmd/devcert / tools/pki 的输出。
 * pin 不匹配一律 CertificateException，上层据此如实报错，**绝不跳过校验**。
 *
 * W1.5 的变化：这里不再持有任何内置 pin 或内置 CA DER。
 *   - 旧实现把 devcert CA 当信任锚做链校验 + 比 pin，于是"换生产证书"必须改源码；
 *   - 现在信任锚就是 manifest 给的那条 pin：用它**代替**链校验，而不是叠加。
 *     这与 Windows 原生（`tls_schannel.cpp` 的 SCH_CRED_MANUAL_CRED_VALIDATION +
 *     握手内 pin 比对）和 Go（`secure.IssuingCA` + `PinSet.Verify`）是同一条口径：
 *     **不接受"跳过证书校验"，只接受"用 pin 取代链校验"**。
 *
 * 固定的对象是**签发叶子的中间 CA**（三端口径一致，D-053）：
 * 叶子 90 天换一次私钥，钉叶子意味着每次续期都要把所有客户端重新配一遍 pin；
 * 钉中间 CA 之后续期对客户端零动作，且叶子私钥泄露时 pin 仍然有效。
 * 要求服务端把中间 CA 随叶子一起发出来：链上只有叶子时报 `TLS_CHAIN_INCOMPLETE`，
 * **不退回**去比叶子——退回去会让"一半客户端钉叶子、一半钉中间"的混用状态活下来。
 *
 * 不做主机名校验：这是按 IP 直连的内网 LAN 场景，证书 SAN 只有 127.0.0.1/localhost；
 * 而 pin 已经把身份绑定到具体公钥（比主机名更强），因此用 SSLSocket 直连时不启用
 * 主机名校验是安全的——不需要也不应该为了 SAN 去放宽 pin。
 */
object TlsPin {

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

    /**
     * 构造**pin 锚定**的 TrustManager：链首叶子必须由「SPKI pin 命中给定集合」的 CA 签发。
     *
     * pins 来自验签通过的 manifest（1..4 条，支持轮换期新旧并存）。空集合直接抛异常：
     * 没有身份就不该连——那正是"静默接受任意证书"的入口。
     */
    fun trustManagers(pins: List<String>): Array<TrustManager> {
        require(pins.isNotEmpty()) { "TLS pin 不能为空：没有身份固定就不该连（来源：签名 manifest）" }
        val expected = pins.map { normalizePin(it) }.toSet()
        return arrayOf(PinAnchorTrustManager(expected))
    }

    /**
     * **仅 pin** 的 TrustManager：不校验证书链，只要求叶子 SPKI pin 与期望值逐字节相同。
     *
     * 为什么 P2P 会话通道不能复用 [trustManagers]：被控端的会话身份是**进程内一次性自签证书**
     * （或运维部署的 PFX），没有中间 CA 可钉，那里比的是叶子。这与 native 客户端
     * （`tls_schannel.cpp` 的 SCH_CRED_MANUAL_CRED_VALIDATION + 握手内 pin 比对）同一条口径。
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
            "TLS pin 必须是 64 位 hex（来源：签名 manifest 的 pins）"
        }
        return value.lowercase()
    }

    /**
     * pin 锚定 + 有效期检查的 TrustManager。
     *
     * 为什么不再叠一层系统根链校验：生产链是「离线根 → 中间 CA → 叶子」，客户端的信任锚是
     * 中间 CA 的 pin，根只在签发机上。要求客户端也装根，等于把"换根"变成另一个发版动作。
     * 有效期必须自己判——跳过链校验之后，没有任何一方还在检查 notBefore/notAfter。
     */
    private class PinAnchorTrustManager(private val expectedPins: Set<String>) : X509TrustManager {
        override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit

        override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()

        override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
            val certificates = chain ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链")
            val issuer = issuerOf(certificates)
            val leaf = certificates[0] as X509Certificate
            try {
                leaf.checkValidity()
                issuer.checkValidity()
            } catch (e: CertificateExpiredException) {
                throw CertificateException("TLS_CERT_EXPIRED: ${e.message}")
            } catch (e: CertificateNotYetValidException) {
                throw CertificateException("TLS_CERT_NOT_YET_VALID: ${e.message}")
            }
            val actual = spkiPin(issuer.publicKey.encoded)
            val matched = expectedPins.any { constantTimeEquals(actual, it) }
            if (!matched) {
                throw CertificateException(
                    "TLS_PIN_MISMATCH: 对端签发 CA 的 spki=$actual 不在 manifest 的 " +
                        "${expectedPins.size} 条 pin 里",
                )
            }
        }
    }
}
