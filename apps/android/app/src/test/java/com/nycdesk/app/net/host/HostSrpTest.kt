package com.nycdesk.app.net.host

import com.nycdesk.app.crypto.Srp6a
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.math.BigInteger
import java.security.SecureRandom

/**
 * SRP-6a 服务端与**真实的客户端实现**（`crypto/Srp6a`，主控端生产代码）互相校验。
 *
 * 为什么这条必须是跨端用例：两边各写一份公式、各自自测"我算出来的等于我算出来的"，
 * 在参数顺序或 PAD 口径不一致时**永远绿**（CREW 2026-11-26 的硬教训）。这里客户端用的
 * 就是 App 里跑的那份代码，服务端是新建的 `HostSrp`——两边能对上才算数。
 */
class HostSrpTest {

    private val code = "ABCD-2345"
    private val normalized = "ABCD2345"

    private fun clientA(random: SecureRandom = SecureRandom()): Pair<BigInteger, BigInteger> {
        val srp = Srp6a()
        var a: BigInteger
        do {
            val raw = ByteArray(32).also { random.nextBytes(it) }
            a = BigInteger(1, raw)
        } while (a == BigInteger.ZERO)
        return a to srp.clientA(a)
    }

    private fun pad(value: BigInteger): ByteArray {
        val raw = value.toByteArray()
        val out = ByteArray(256)
        val copy = minOf(256, raw.size)
        System.arraycopy(raw, raw.size - copy, out, 256 - copy, copy)
        return out
    }

    @Test
    fun `服务端接受真客户端的证明并给出客户端能验的 M2`() {
        val srp = Srp6a()
        val (a, aPub) = clientA()
        val host = HostSrp(code)
        val challenge = host.start()

        assertEquals(16, challenge.salt.size)
        assertEquals(256, challenge.serverB.size)

        val serverB = BigInteger(1, challenge.serverB)
        val premaster = srp.clientPremaster(Srp6a.SRP_USERNAME, normalized, challenge.salt, a, serverB)
        val key = srp.sessionKey(premaster)
        val m1 = srp.proofM1(Srp6a.SRP_USERNAME, challenge.salt, aPub, serverB, key)
        val expectedM2 = srp.proofM2(aPub, m1, key)

        val result = host.verify(pad(aPub), m1)

        assertTrue("合法客户端必须通过", result.authenticated)
        assertArrayEquals("M2 必须与客户端独立算出的值一致", expectedM2, result.proofM2)
    }

    @Test
    fun `配对码错时不抛异常而是明确判为未认证`() {
        val srp = Srp6a()
        val (a, aPub) = clientA()
        val host = HostSrp("ABCD-2345")
        val challenge = host.start()

        val serverB = BigInteger(1, challenge.serverB)
        val wrongPremaster = srp.clientPremaster("nycdesk", "ZZZZ2345", challenge.salt, a, serverB)
        val wrongKey = srp.sessionKey(wrongPremaster)
        val wrongM1 = srp.proofM1("nycdesk", challenge.salt, aPub, serverB, wrongKey)

        val result = host.verify(pad(aPub), wrongM1)

        assertFalse("码错必须判未认证", result.authenticated)
        assertEquals("未认证时不应给出 M2", 0, result.proofM2.size)
    }

    @Test
    fun `篡改一个字节的 M1 必须被拒`() {
        val srp = Srp6a()
        val (a, aPub) = clientA()
        val host = HostSrp(code)
        val challenge = host.start()
        val serverB = BigInteger(1, challenge.serverB)
        val key = srp.sessionKey(srp.clientPremaster(Srp6a.SRP_USERNAME, normalized, challenge.salt, a, serverB))
        val m1 = srp.proofM1(Srp6a.SRP_USERNAME, challenge.salt, aPub, serverB, key)
        m1[0] = (m1[0].toInt() xor 0x01).toByte()

        assertFalse(host.verify(pad(aPub), m1).authenticated)
    }

    @Test
    fun `A 越界或长度不符一律不认证`() {
        val host = HostSrp(code)
        host.start()
        assertFalse("全零 A 必须拒", host.verify(ByteArray(256), ByteArray(32)).authenticated)

        val short = HostSrp(code)
        short.start()
        assertFalse("长度不符必须拒", short.verify(ByteArray(255), ByteArray(32)).authenticated)
    }

    @Test
    fun `同一挑战只能验一次`() {
        val host = HostSrp(code)
        val challenge = host.start()
        val srp = Srp6a()
        val (a, aPub) = clientA()
        val serverB = BigInteger(1, challenge.serverB)
        val key = srp.sessionKey(srp.clientPremaster(Srp6a.SRP_USERNAME, normalized, challenge.salt, a, serverB))
        val m1 = srp.proofM1(Srp6a.SRP_USERNAME, challenge.salt, aPub, serverB, key)
        host.verify(pad(aPub), m1)
        assertThrows(IllegalStateException::class.java) { host.verify(pad(aPub), m1) }
    }

    @Test
    fun `没有配对码时构造即拒绝`() {
        assertThrows(IllegalArgumentException::class.java) { HostSrp("") }
        assertThrows(IllegalArgumentException::class.java) { HostSrp("   ") }
        assertThrows(IllegalArgumentException::class.java) { HostSrp("ABC") }
    }

    @Test
    fun `规范化与 native NormalizePairCode 同口径`() {
        assertEquals("ABCD2345", HostSrp.normalize("abcd-2345"))
        assertEquals("ABCD2345", HostSrp.normalize(" AB CD 2345 "))
        assertEquals("123456", HostSrp.normalize("123-456"))
        assertEquals("", HostSrp.normalize("ABCD 23456"))
        assertEquals("", HostSrp.normalize("ABCD_234"))
    }
}
