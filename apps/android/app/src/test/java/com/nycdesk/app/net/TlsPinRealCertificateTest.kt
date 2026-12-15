package com.nycdesk.app.net

import java.io.ByteArrayInputStream
import java.security.MessageDigest
import java.security.cert.CertificateException
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import org.junit.Assert.*
import org.junit.Test

/**
 * 用**真宿主进程生成的证书**钉死会话通道的自签身份判定（NYCD-124）。
 *
 * 为什么夹具必须是真宿主的产物，而不是 openssl 现造的：NYCD-123 的缺陷是
 * `CryptEncodeObjectEx(X509_CERT)` 把 `signatureValue` **反转**写进 DER ——
 * 一张"自签却自签验不过"的证书。openssl 造的证书不会有那个字节序问题，
 * 夹具会天生验得过，于是 `TlsPin.identityOf` 的自签判定永远拿不到真实输入，
 * 也就永远绿（这就是 2026-11-26 那条硬教训：夹具与实现错在同一个假设上）。
 *
 * 夹具来源（每个文件 = 一段独立进程的真产物，`/tls/host_*_session*.pem`）：
 *
 * | 文件 | 谁生成 | 自签验签 |
 * |---|---|---|
 * | `host_real_session_a.pem` | 修好的 `nycdesk_host.exe`，进程 1（`--profile test --listen 127.0.0.1:17931 --require-code … --serve`） | 通过 |
 * | `host_real_session_b.pem` | 同一二进制，**另一个进程**（端口 17932） | 通过 |
 * | `host_handoff_session.pem` | Captain 用修好的二进制起的宿主（`handoffs/real-session-cert/leaf.pem`） | 通过 |
 * | `host_prefix_reversed_session.pem` | **修前**的宿主（`D:\MyProg\NYCDesk\build\win_media\nycdesk_host.exe`，2026-12-02 构建，NYCD-123 之前） | **不通过**（signatureValue 被反转） |
 *
 * 期望的 pin 是**交叉来源**的常量，不是从夹具里现算的：宿主自己的启动行
 * `session_tls=on spki_pin=<64 hex>`，以及
 * `openssl x509 -in <pem> -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256` 两条独立的路径各得一份，
 * 两者一致才写进下面。这样"pin == SHA-256(SPKI)"这条断言就不是 `TlsPin.spkiPin` 自己证明自己。
 *
 * 注意夹具的有效期只有 1 天（宿主的会话证书就是 notBefore=启动时刻、notAfter=+1 天）。
 * 所以这里**只**断言 [TlsPin.identityOf]（它不看有效期），跑有效期那一段的是
 * `tofuTrustManagers`/`pinOnlyTrustManagers`，本文件不碰 —— 否则这套用例明天就红。
 */
class TlsPinRealCertificateTest {

    private data class Fixture(val resource: String, val expectedPin: String)

    /** 三张真证书，来自三段独立进程；pin 双向核对过（见类注释）。 */
    private val realCertificates = listOf(
        Fixture("host_real_session_a.pem", "291189275d95df87e970f3d7b41398076987fe70722bfea0cdcbbca61a5621b1"),
        Fixture("host_real_session_b.pem", "3df1dd3bb8b5ab339673c9c2a245c19a729294b09952084680da36cce247f6b2"),
        Fixture("host_handoff_session.pem", "e29d2669ebbdb96f3bc810330d5d71eaa12e5c99e10296cf79e483bae2171625"),
    )

    /** 修前宿主产出的那张（同一 CN、同一套编码路径，只差 signatureValue 的字节序）。 */
    private val preFixCertificate = Fixture(
        "host_prefix_reversed_session.pem",
        "3d673001ee74fbba408647e01a23d6b75e74f2a64a0a15558b1323654d7cb2a4",
    )

    @Test
    fun pinOnlyTrustManagerRejectsExpiredCertificateEvenWhenPinMatches() {
        val certificate = load(realCertificates[0].resource)
        val manager = TlsPin.pinOnlyTrustManagers(realCertificates[0].expectedPin)
            .filterIsInstance<javax.net.ssl.X509TrustManager>().single()
        try {
            manager.checkServerTrusted(arrayOf(certificate), "EC")
            fail("正确 pin 不能绕过证书有效期")
        } catch (e: CertificateException) {
            assertTrue("应明确报过期证书，实际：${e.message}", e.message?.startsWith("TLS_CERT_EXPIRED") == true)
        }
    }

    @Test
    fun realHostCertificate_processOne_isItsOwnIssuerAndPinIsSha256OfSpki() {
        val fixture = realCertificates[0]
        val certificate = load(fixture.resource)

        assertSame(
            "自签叶子的身份就是它自己：只有一张证书且自签验得过时必须被接受",
            certificate,
            TlsPin.identityOf(arrayOf<X509Certificate>(certificate)),
        )
        assertEquals(
            "pin 必须是 SHA-256(SPKI)，与宿主启动行 spki_pin= 逐字节相同",
            fixture.expectedPin,
            TlsPin.identityPinOf(arrayOf<X509Certificate>(certificate)),
        )
        assertEquals(
            "pin 必须等于对 SPKI DER 独立算出的 SHA-256（用 JDK 自己算，不复用 TlsPin.spkiPin）",
            fixture.expectedPin,
            sha256Hex(certificate.publicKey.encoded),
        )
        assertEquals(
            "会话通道取的是叶子 pin，与身份 pin 同一张证书上必须相同（NYCD-123 的修复没有改 SPKI）",
            fixture.expectedPin,
            TlsPin.pinOf(arrayOf<X509Certificate>(certificate)),
        )
    }

    @Test
    fun realHostCertificate_processTwo_isItsOwnIssuerAndPinDiffersBetweenProcesses() {
        // 同一二进制跑两次 = 两张不同的身份：这条同时证明夹具真的来自两个进程，而不是同一个文件抄了两遍。
        val second = load(realCertificates[1].resource)
        assertSame(second, TlsPin.identityOf(arrayOf<X509Certificate>(second)))
        assertEquals(realCertificates[1].expectedPin, TlsPin.identityPinOf(arrayOf<X509Certificate>(second)))
        assertEquals(realCertificates[1].expectedPin, sha256Hex(second.publicKey.encoded))
        assertTrue(
            "两段进程生成的会话身份必须不同，否则夹具没有覆盖「每次启动换一张」",
            realCertificates[0].expectedPin != realCertificates[1].expectedPin,
        )
    }

    @Test
    fun realHostCertificate_fromCaptainHandoff_isAccepted() {
        val fixture = realCertificates[2]
        val certificate = load(fixture.resource)
        assertSame(certificate, TlsPin.identityOf(arrayOf<X509Certificate>(certificate)))
        assertEquals(fixture.expectedPin, TlsPin.identityPinOf(arrayOf<X509Certificate>(certificate)))
        assertEquals(fixture.expectedPin, sha256Hex(certificate.publicKey.encoded))
    }

    @Test
    fun reversedSignatureValue_isRejectedAsChainIncomplete() {
        // 等价构造：拿真证书，只把 DER 里 signatureValue 的字节反转 —— 这正是修前宿主发出去的东西。
        for (fixture in realCertificates) {
            val certificate = load(fixture.resource)
            val reversed = loadDer(reverseSignatureValue(certificate.encoded))
            assertTrue(
                "构造出来的必须是「自签但验不过」：subject==issuer 已经不再是判据",
                reversed.subjectDN == reversed.issuerDN,
            )
            assertRejectedAsChainIncomplete(reversed, "反转 signatureValue 的 ${fixture.resource}")
        }
    }

    @Test
    fun preFixHostCertificate_isRejectedExactlyLikeTheFieldFailure() {
        // 不是等价构造：这是**修前宿主自己产出的**证书，真机上报的就是这条失败。
        val broken = load(preFixCertificate.resource)
        assertRejectedAsChainIncomplete(broken, "修前宿主产出的 ${preFixCertificate.resource}")
        assertEquals(
            "字节反转不改 SPKI：所以 NYCD-123 修好之后不会有「身份变更」提示，pin 口径不变",
            preFixCertificate.expectedPin,
            sha256Hex(broken.publicKey.encoded),
        )
    }

    @Test
    fun reversingPreFixCertificateSignature_makesItAcceptableUnderTheSamePin() {
        // 双向证明：把修前那张的 signatureValue 反转回来（= 正确字节序），同一张证书就被接受了。
        // 既证明「唯一的缺陷就是字节序」，也证明判据正是「自签验得过」而不是别的东西（CN/有效期/序列号）。
        val repaired = loadDer(reverseSignatureValue(load(preFixCertificate.resource).encoded))
        assertSame(
            "反转回来之后必须被接受，否则说明拒绝的原因不是签名",
            repaired,
            TlsPin.identityOf(arrayOf<X509Certificate>(repaired)),
        )
        assertEquals(preFixCertificate.expectedPin, sha256Hex(repaired.publicKey.encoded))
    }

    @Test
    fun singleLeafIssuedByAnotherCa_isRejectedAsChainIncomplete() {
        // 隐含前提之一：单独一张叶子只有在「subject == issuer 且自签验得过」时才被当成身份。
        // 由别人签发却只发叶子 = 部署漏发了链，必须报链不完整，不能把「缺链」洗成「换身份」。
        val leaf = load("leaf_a.pem")
        assertTrue("夹具前提：这张叶子是 CA 签的", leaf.subjectDN != leaf.issuerDN)
        assertRejectedAsChainIncomplete(leaf, "只发了 leaf_a（缺签发 CA）")
    }

    @Test
    fun duplicatedSelfSignedLeaf_isRejectedBecauseItHasNoCaBasicConstraints() {
        // 隐含前提之二，也是最可能的「下一次真机失败」：链长 >= 2 时走 issuerOf，那里要求候选证书
        // basicConstraints >= 0（CA）。宿主的会话证书是**叶子形态**（没有 basicConstraints 扩展），
        // 所以一张证书被发两遍（TLS 允许，某些中间件会补齐链）就从「自签接受」变成 TLS_CHAIN_INCOMPLETE。
        // 这里钉住的是**当前行为**，不是我认为对的行为：要改就得连 issuerOf 的 CA 判据一起改，
        // 而不是让某一次改动把它悄悄翻过去（届时这条用例会红，提醒改的人先读报告 NYCD-124）。
        val certificate = load(realCertificates[0].resource)
        assertEquals("夹具前提：宿主会话证书没有 basicConstraints（-1 = 不是 CA）", -1L, certificate.basicConstraints.toLong())
        assertRejectedAsChainIncomplete(
            arrayOf<X509Certificate>(certificate, certificate),
            "同一张自签叶子被发了两次",
        )
    }

    private fun assertRejectedAsChainIncomplete(certificate: X509Certificate, what: String) =
        assertRejectedAsChainIncomplete(arrayOf<X509Certificate>(certificate), what)

    private fun assertRejectedAsChainIncomplete(chain: Array<X509Certificate>, what: String) {
        try {
            val identity = TlsPin.identityOf(chain)
            fail("必须拒绝（$what），实际接受了 ${identity.subjectDN}")
        } catch (e: CertificateException) {
            assertTrue(
                "要报 TLS_CHAIN_INCOMPLETE（NYCD-123 修前的现场码），实际：${e.message}",
                e.message?.startsWith("TLS_CHAIN_INCOMPLETE") == true,
            )
        }
    }

    private fun load(resource: String): X509Certificate = TlsTestServer.certificate(resource)

    private fun loadDer(der: ByteArray): X509Certificate =
        CertificateFactory.getInstance("X.509").generateCertificate(ByteArrayInputStream(der)) as X509Certificate

    /** JDK 自己算的 SPKI SHA-256：不复用 `TlsPin.spkiPin`，否则"实现证明实现"。 */
    private fun sha256Hex(der: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(der).joinToString("") { "%02x".format(it.toInt() and 0xFF) }

    /**
     * 把 X.509 的 `signatureValue` 字节反转，其余字节一个不动。
     *
     * 不引入 ASN.1 库：证书的顶层就是 `SEQUENCE { tbsCertificate, signatureAlgorithm, signatureValue }`，
     * 第三个元素是 BIT STRING，跳过它的 unused-bits 字节后剩下的就是签名本身。
     */
    private fun reverseSignatureValue(certificateDer: ByteArray): ByteArray {
        val der = certificateDer.copyOf()
        // Certificate SEQUENCE 的头跳过去，之后两个元素整段跳过，第三个就是 signatureValue。
        var offset = contentStart(der, 0)
        offset = skipTlv(der, offset)
        offset = skipTlv(der, offset)
        require(der[offset] == 0x03.toByte()) { "证书第三个元素不是 BIT STRING（0x${der[offset]}）" }
        val contentStart = contentStart(der, offset) + 1
        val contentEnd = contentEnd(der, offset)
        var left = contentStart
        var right = contentEnd - 1
        while (left < right) {
            val swap = der[left]
            der[left] = der[right]
            der[right] = swap
            left++
            right--
        }
        return der
    }

    private fun contentStart(der: ByteArray, offset: Int): Int {
        val first = der[offset + 1].toInt() and 0xFF
        return if (first and 0x80 == 0) offset + 2 else offset + 2 + (first and 0x7F)
    }

    private fun contentEnd(der: ByteArray, offset: Int): Int {
        val first = der[offset + 1].toInt() and 0xFF
        val length = if (first and 0x80 == 0) {
            first
        } else {
            var value = 0
            for (i in 0 until (first and 0x7F)) value = (value shl 8) or (der[offset + 2 + i].toInt() and 0xFF)
            value
        }
        return contentStart(der, offset) + length
    }

    private fun skipTlv(der: ByteArray, offset: Int): Int = contentEnd(der, offset)
}
