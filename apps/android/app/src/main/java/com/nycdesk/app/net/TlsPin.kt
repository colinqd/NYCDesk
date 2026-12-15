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

    /**
     * 「这台服务器是谁」——TOFU 记录与握手校验共用的一次判定。
     *
     * 链上有签发 CA 就用 CA（续期换叶子对客户端零动作，见 [issuerOf] 的说明）；
     * **只有一张自签证书**时用叶子：自建服务器（方案 §P3）最常见的形态就是一张 pem，
     * 它没有中间 CA，此时叶子**就是**自己的签发者，拒绝它是把「一个人也能起服务器」这条
     * 路堵死。判据是「subject == issuer 且自己的签名能验过」，不是「链短就凑合」——
     * 一张由别人签发却只发了叶子的证书仍然报 `TLS_CHAIN_INCOMPLETE`（那是部署漏发了链，
     * 退回比叶子等于把「缺链」洗成「换身份」）。
     */
    internal fun identityOf(chain: Array<out Certificate>?): X509Certificate {
        val certificates = chain ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链")
        if (certificates.size >= 2) return issuerOf(certificates)
        val leaf = certificates.firstOrNull() as? X509Certificate
            ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 链首不是 X.509 证书")
        val selfSigned = leaf.subjectDN == leaf.issuerDN &&
            runCatching { leaf.verify(leaf.publicKey) }.isSuccess
        if (!selfSigned) {
            throw CertificateException(
                "TLS_CHAIN_INCOMPLETE: 服务端只发了叶子证书（${leaf.subjectDN}），" +
                    "它由 ${leaf.issuerDN} 签发，而这张签发 CA 没有随链发出来",
            )
        }
        return leaf
    }

    /** 对端的身份指纹（见 [identityOf]）。取不到时返回 null（展示用，不参与判定）。 */
    fun identityPinOf(chain: Array<out Certificate>?): String? =
        runCatching { identityOf(chain).publicKey.encoded }.getOrNull()?.let { spkiPin(it) }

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
     * 构造**pin 锚定**的 TrustManager：链首叶子必须由「SPKI pin 命中给定集合」的身份签发。
     *
     * pins 来自验签通过的 manifest（1..4 条，支持轮换期新旧并存）或用户显式填写。
     * 空集合直接抛异常：没有身份就不该连——那正是"静默接受任意证书"的入口。
     * （留空想连的用户走 [tofuTrustManagers]，由方案 §P0 明确成「首次信任」，不是这里。）
     */
    fun trustManagers(pins: List<String>): Array<TrustManager> {
        require(pins.isNotEmpty()) { "TLS pin 不能为空：没有身份固定就不该连（来源：签名 manifest）" }
        val expected = pins.map { normalizePin(it) }.toSet()
        return arrayOf(PinAnchorTrustManager(expected))
    }

    /**
     * **首次信任（TOFU）**的 TrustManager（方案 §P0）。
     *
     * 与 [trustManagers] 的区别只有一条：没有记录时**接受并记下**，而不是拒绝。
     * 有记录却对不上时抛 [TlsIdentityChangedException] —— 它不是"失败到底"，
     * 而是"把新旧指纹交给界面出提示、用户点一下就能继续"的信号。
     *
     * [onAccept] 在服务端身份**每次都验过之后**调用（含首次与一致时）：调用方据此
     * 落盘「第一次见到」的记录，并在一致时刷新记录所属端点（比如同一 CA 换了新叶子）。
     * 调用发生在握手线程上，实现必须是线程安全的。
     */
    fun tofuTrustManagers(
        addr: String,
        knownPin: String?,
        onAccept: (String) -> Unit,
    ): Array<TrustManager> = arrayOf(object : X509TrustManager {
        override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit

        override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()

        override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
            val certificates = chain ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链")
            val identity = identityOf(certificates)
            // 跳过链校验之后没有任何一方还在检查有效期，只能自己判（与 PinAnchorTrustManager 同口径）。
            checkValidity(certificates[0] as X509Certificate, identity)
            val presented = spkiPin(identity.publicKey.encoded)
            when (TofuStore.decide(knownPin, presented).verdict) {
                TofuStore.Verdict.CHANGED ->
                    throw TlsIdentityChangedException(addr, normalizePin(knownPin), presented)
                TofuStore.Verdict.FIRST_USE, TofuStore.Verdict.MATCH -> onAccept(presented)
            }
        }
    })

    /**
     * **只看、不判身份**的 TrustManager：记下叶子的 SPKI pin，放行握手。
     *
     * 给直连的探测用（[DirectProbe]）：第一次连接还没有 pin 可校，但要先把指纹拿到手给用户看。
     * 与 [tofuTrustManagers] 的区别只在取哪个对象：那边取的是**身份**（有中间 CA 就是 CA），
     * 那边建会话时比较的是**叶子**（[pinOnlyTrustManagers]）—— 探测取 CA 会让下一跳
     * 以 `TLS_PIN_MISMATCH` 失败，看起来像"服务器换了证书"，其实是取错了对象。
     *
     * 为什么把有效期检查留在这里而不是各写一遍：跳过链校验之后没有别人再查 notBefore/notAfter，
     * 三个 Manager（pin / tofu / 这一个）必须同一口径（与 [checkValidity] 共用一份）。
     */
    fun captureLeafPinTrustManager(onPin: (String) -> Unit): X509TrustManager =
        object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit

            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()

            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                val certificates = chain ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 服务端未提供证书链")
                checkValidity(certificates[0] as X509Certificate, certificates[0] as X509Certificate)
                onPin(pinOf(certificates) ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 链首不是 X.509 证书"))
            }
        }

    /** 有效期检查（网龄越界的证书在两个 Manager 里的处置必须一致）。 */
    private fun checkValidity(leaf: X509Certificate, identity: X509Certificate) {
        try {
            leaf.checkValidity()
            if (identity !== leaf) identity.checkValidity()
        } catch (e: CertificateExpiredException) {
            throw CertificateException("TLS_CERT_EXPIRED: ${e.message}")
        } catch (e: CertificateNotYetValidException) {
            throw CertificateException("TLS_CERT_NOT_YET_VALID: ${e.message}")
        }
    }

    /** 两个 pin 是否相同（定长逐字节异或，供 [TofuStore] 与下面的 Manager 共用一份）。 */
    fun samePin(a: String, b: String): Boolean = constantTimeEquals(a.lowercase(), b.lowercase())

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
                // pin 正确只证明公钥身份；它不能让尚未生效或已经过期的证书重新有效。
                checkValidity(leaf, leaf)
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
            val identity = identityOf(certificates)
            checkValidity(certificates[0] as X509Certificate, identity)
            val actual = spkiPin(identity.publicKey.encoded)
            if (expectedPins.none { samePin(actual, it) }) {
                // 文案必须把**服务器给的**和**你配置的**并排列出来（方案 §P0「错误文案带指纹前缀」）：
                // 只说「pin 不一致」时，用户无法判断是自己填错了还是服务器换了证书。
                throw TlsPinMismatchException(expectedPins.toList(), actual)
            }
        }
    }
}

/**
 * 服务端出示的身份与**你配置的** pin 对不上（显式 pin / 签名 manifest 两条路）。
 *
 * 带上两侧的完整值：界面显示前缀（16 位，够认清），日志里能拿到完整 64 位去和
 * `openssl ... | sha256` 对账。只把值塞进 message 字符串会让调用方没法分开取用。
 */
class TlsPinMismatchException(val expected: List<String>, val actual: String) :
    CertificateException(
        "TLS_PIN_MISMATCH: 服务器给的是 ${TofuStore.prefix(actual, PREFIX_DIGITS)}，" +
            "你配置的是 ${expected.joinToString("、") { TofuStore.prefix(it, PREFIX_DIGITS) }}",
    ) {
    companion object {
        /** 界面里可读的前缀长度：8 位太短（两台服务器可能撞前 8 位吗？不会，但 16 位更好核对），64 位太长读不完。 */
        const val PREFIX_DIGITS = 16
    }
}

/**
 * 服务端身份**变了**（TOFU）：上次是 [knownPin]，这次是 [presentedPin]。
 *
 * 单独一个类型而不是复用 `TLS_PIN_MISMATCH`：两者的处置动作相反 ——
 * pin 不匹配是「你配置的值不对，去改配置」，身份变化是「服务器换证书了，点一下继续就行」。
 * 混成一种，界面就只能给出一句两边都不适用的话（NYCD-34 那类"安全错误被洗成超时"的近亲）。
 */
class TlsIdentityChangedException(val addr: String, val knownPin: String, val presentedPin: String) :
    CertificateException(
        "TLS_IDENTITY_CHANGED: $addr 的身份变了（上次 ${TofuStore.prefix(knownPin)}，" +
            "这次 ${TofuStore.prefix(presentedPin)}）",
    )
