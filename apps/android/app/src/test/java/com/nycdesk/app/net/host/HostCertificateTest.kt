package com.nycdesk.app.net.host

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.security.MessageDigest
import java.security.SignatureException
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate

/**
 * 自签证书的 DER 构建与"自签名真的有效"。
 *
 * 这条用例的**反例**部分比正例更重要（NYCD-124）：主控端的 TOFU 判定里
 * `leaf.verify(leaf.publicKey)` 是必经之路，而一个把签名原样复制进去的实现、
 * 或者一个把 tbsCertificate 与 signatureValue 对不上的实现，正例照样可能绿。
 * 所以这里既断言好证书能验过，也断言**改一个字节就验不过**。
 */
class HostCertificateTest {

    private fun parse(der: ByteArray): X509Certificate =
        CertificateFactory.getInstance("X.509").generateCertificate(der.inputStream()) as X509Certificate

    @Test
    fun `EC 自签证书可解析且自签名有效`() {
        val identity = HostTestCerts.ec
        val cert = parse(identity.certificateDer)

        assertEquals("主体与签发者必须是同一个 DN（否则被当成缺中间 CA）", cert.subjectDN, cert.issuerDN)
        cert.checkValidity()
        cert.verify(cert.publicKey) // 自签名有效
        assertEquals("EC", cert.publicKey.algorithm)
        assertTrue("必须带 basicConstraints", cert.basicConstraints >= 0)
        assertTrue("必须允许数字签名", cert.keyUsage?.get(0) == true)
    }

    @Test
    fun `RSA 自签证书同样可验`() {
        val identity = HostTestCerts.rsa
        val cert = parse(identity.certificateDer)
        assertEquals(cert.subjectDN, cert.issuerDN)
        cert.verify(cert.publicKey)
        assertEquals("RSA", cert.publicKey.algorithm)
    }

    @Test
    fun `改掉签名的最后一个字节必须验不过`() {
        val identity = HostTestCerts.ec
        val tampered = identity.certificateDer.copyOf()
        tampered[tampered.size - 1] = (tampered[tampered.size - 1].toInt() xor 0xFF).toByte()
        val cert = try {
            parse(tampered)
        } catch (_: Exception) {
            // 解析阶段就拒收也是"验不过"，但下方正例证明好证书是能解析的。
            return
        }
        assertThrows("坏签名必须被 verify 拒绝", SignatureException::class.java) {
            cert.verify(cert.publicKey)
        }
    }

    @Test
    fun `指纹等于证书 SPKI 的 SHA-256`() {
        val identity = HostTestCerts.ec
        val cert = parse(identity.certificateDer)
        val expected = MessageDigest.getInstance("SHA-256").digest(cert.publicKey.encoded)
        val expectedHex = expected.joinToString("") { "%02x".format(it) }

        assertEquals(expectedHex, identity.fingerprintHex)
        assertEquals(64, identity.fingerprintHex.length)
        assertEquals("SPKI 必须与证书里的公钥逐字节一致", expectedHex, HostIdentity.fingerprintOf(cert))
    }

    @Test
    fun `私钥与证书是同一对`() {
        val identity = HostTestCerts.ec
        val cert = parse(identity.certificateDer)
        // 用私钥签名、用证书里的公钥验签：这是 TLS 握手真正依赖的那条一致性。
        val payload = "nycdesk-probe".toByteArray()
        val signature = java.security.Signature.getInstance("SHA256withECDSA").run {
            initSign(identity.privateKey)
            update(payload)
            sign()
        }
        val ok = java.security.Signature.getInstance("SHA256withECDSA").run {
            initVerify(cert.publicKey)
            update(payload)
            verify(signature)
        }
        assertTrue(ok)
    }

    @Test
    fun `HostIdentity_of 会重新从证书取指纹`() {
        val cert = parse(HostTestCerts.ec.certificateDer)
        val rebuilt = HostIdentity.of(HostTestCerts.ec.privateKey, HostTestCerts.ec.certificateDer)
        assertEquals(HostIdentity.fingerprintOf(cert), rebuilt.fingerprintHex)
        assertNotNull(rebuilt.certificate)
    }

    @Test
    fun `两张证书的序列号与指纹都不相同`() {
        val a = parse(HostTestCerts.ec.certificateDer)
        val b = parse(HostTestCerts.rsa.certificateDer)
        assertNotEquals(a.serialNumber, b.serialNumber)
        assertNotEquals(a.publicKey.encoded.contentToString(), b.publicKey.encoded.contentToString())
    }
}
