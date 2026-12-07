package com.nycdesk.server.core

import java.security.cert.CertificateException
import java.security.cert.X509Certificate

/**
 * 更新服务器的身份：**pin 就是信任锚**（钉签发叶子的 CA 的 SPKI SHA-256）。
 *
 * 为什么更新下载也要钉：清单里带着 APK 的 sha256 与发布签名指纹，但清单本身是走 TLS
 * 取回来的 —— TLS 一旦被中间人替换，攻击者可以递一份"自己签的清单 + 自己的 APK"，
 * 后面两道校验都会乖乖通过。所以信任的起点必须是"连接到的是哪台服务器"。
 *
 * 口径与客户端 `apps/android/.../net/TlsPin.kt`、Go 侧 `secure.FingerprintSPKI` 逐字节相同：
 * - 对 **SubjectPublicKeyInfo DER** 求 SHA-256，64 位小写 hex（不是对整张证书）；
 * - 钉**签发叶子的 CA**（D-053），不是叶子：叶子续期换私钥时 CA 不变，不必重新发版；
 * - 用 pin **取代**链校验（不是叠加）：私有 CA 本来就不在系统根里；
 * - 要求服务端把签发 CA 随叶子发出来；链上只有叶子时报 [UpdateTlsPin.CHAIN_INCOMPLETE]，
 *   **不退回**去比叶子 —— 退回去会让"一半客户端钉叶子、一半钉 CA"的混用状态活下来。
 *
 * 这里刻意不重复实现 pin 计算：[CertificatePins.spkiSha256Hex] 已经是三端口径的实现，
 * 另写一份只会让两处一起漂移。
 */
object UpdateTlsPin {
    /** 服务端只发了叶子（或链上没人签发它）：部署问题，不是"连到了别的服务器"。 */
    const val CHAIN_INCOMPLETE = "tls_chain_incomplete"

    /** 链上签发 CA 的指纹不在钉表里：这是身份不匹配，必须与网络故障分开。 */
    const val PIN_MISMATCH = "tls_pin_mismatch"

    /** 钉表为空 = 通道关闭（不是"跳过校验"）。 */
    const val PIN_MISSING = "tls_update_pin_missing"

    /**
     * 解析钉表文件：一行一条 64 位 hex，`#` 起头是注释，空行忽略。
     *
     * 非法行**报错而不是跳过**：跳过一行会让"钉表里还剩一条"看起来正常，
     * 而实际生效的锚已经不是发布方以为的那个了。
     */
    fun parse(text: String): List<String> {
        val pins = mutableListOf<String>()
        text.lineSequence().forEachIndexed { index, raw ->
            val line = raw.substringBefore('#').trim()
            if (line.isEmpty()) {
                return@forEachIndexed
            }
            val pin = CertificatePins.normalizePin(line)
                ?: throw IllegalArgumentException("第 ${index + 1} 行不是 64 位 hex 的 pin：$raw")
            pins += pin
        }
        return pins.distinct()
    }

    /** 触发一次判定：不通过就抛 [UpdateTlsPinException]（带原因码，界面按码给处置）。 */
    fun require(chain: List<X509Certificate>?, pins: List<String>) {
        val expected = pins.mapNotNull { CertificatePins.normalizePin(it) }.distinct()
        if (expected.isEmpty()) {
            throw UpdateTlsPinException(PIN_MISSING, "更新通道没有内置 pin（钉表为空 = 通道关闭）")
        }
        val identity = identityOf(chain)
        val presented = CertificatePins.pinOf(identity)
        if (presented !in expected) {
            throw UpdateTlsPinException(
                PIN_MISMATCH,
                "签发 CA 的指纹 $presented 不在钉表里（期望 ${expected.joinToString(",")}）",
            )
        }
    }

    /**
     * 从对端实际出示的链里找出签发叶子的那张 CA。
     *
     * 判据是"是不是 CA"（basicConstraints ≥ 0）**加上**"能不能验出叶子的签名"，
     * 不是"链够长就行"：链上可能压着交叉签名或别的证书。
     */
    internal fun identityOf(chain: List<X509Certificate>?): X509Certificate {
        val certificates = chain.orEmpty()
        if (certificates.size < 2) {
            val leaf = certificates.firstOrNull()
            throw UpdateTlsPinException(
                CHAIN_INCOMPLETE,
                "服务端只发了 ${certificates.size} 张证书（${leaf?.subjectDN ?: "空"}）：" +
                    "钉中间 CA 需要它随链一起发出来",
            )
        }
        val leaf = certificates.first()
        for (index in 1 until certificates.size) {
            val candidate = certificates[index]
            if (candidate.basicConstraints < 0) continue
            if (runCatching { leaf.verify(candidate.publicKey) }.isSuccess) {
                leaf.checkValidity()
                return candidate
            }
        }
        throw UpdateTlsPinException(
            CHAIN_INCOMPLETE,
            "链上 ${certificates.size} 张证书没有一张签发 ${leaf.subjectDN}",
        )
    }
}

/** pin 判定的失败：带原因码，避免被上层当成"网络不好"重试掉。 */
class UpdateTlsPinException(val reason: String, message: String) : CertificateException(message)
