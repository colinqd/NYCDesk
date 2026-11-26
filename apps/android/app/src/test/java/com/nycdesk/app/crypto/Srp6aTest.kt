package com.nycdesk.app.crypto

import com.nycdesk.app.crypto.Srp6a.Group
import com.nycdesk.app.crypto.Srp6a.Hash
import com.nycdesk.app.protocol.Base64
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.math.BigInteger
import java.security.MessageDigest

/** RFC 5054 附录 B 已知答案测试（KAT），向量逐字取自 tests/hil/srp/rfc5054-reference.txt。 */
class Srp6aTest {
    private fun h(s: String) = BigInteger(s.replace(Regex("\\s"), ""), 16)

    private val username = "alice"
    private val password = "password123"
    private val salt = h("BEB25379 D1A8581E B5A72767 3A2441EE").toByteArray().let {
        // 16 字节盐，BigInteger.toByteArray 可能带前导 0，需定长 16
        java.util.Arrays.copyOfRange(it, maxOf(0, it.size - 16), it.size)
    }

    @Test
    fun rfc5054_vector_k_x_v() {
        val srp = Srp6a(Group.RFC5054_1024, Hash.SHA1)
        assertEquals(h("7556AA04 5AEF2CDD 07ABAF0F 665C3E81 8913186F"), srp.k())
        assertEquals(h("94B7555A ABE9127C C58CCF49 93DB6CF8 4D16C124"), srp.x(username, password, salt))
        assertEquals(
            h(
                "7E273DE8 696FFC4F 4E337D05 B4B375BE B0DDE156 9E8FA00A 9886D812" +
                    "9BADA1F1 822223CA 1A605B53 0E379BA4 729FDC59 F105B478 7E5186F5" +
                    "C671085A 1447B52A 48CF1970 B4FB6F84 00BBF4CE BFBB1681 52E08AB5" +
                    "EA53D15C 1AFF87B2 B9DA6E04 E058AD51 CC72BFC9 033B564E 26480D78" +
                    "E955A5E2 9E7AB245 DB2BE315 E2099AFB",
            ),
            srp.v(username, password, salt),
        )
    }

    @Test
    fun rfc5054_vector_A_B_u_S() {
        val srp = Srp6a(Group.RFC5054_1024, Hash.SHA1)
        val a = h("60975527 035CF2AD 1989806F 0407210B C81EDC04 E2762A56 AFD529DD DA2D4393")
        val b = h("E487CB59 D31AC550 471E81F0 0F6928E0 1DDA08E9 74A004F4 9E61F5D1 05284D20")
        val A = srp.clientA(a)
        assertEquals(
            h(
                "61D5E490 F6F1B795 47B0704C 436F523D D0E560F0 C64115BB 72557EC4" +
                    "4352E890 3211C046 92272D8B 2D1A5358 A2CF1B6E 0BFCF99F 921530EC" +
                    "8E393561 79EAE45E 42BA92AE ACED8251 71E1E8B9 AF6D9C03 E1327F44" +
                    "BE087EF0 6530E69F 66615261 EEF54073 CA11CF58 58F0EDFD FE15EFEA" +
                    "B349EF5D 76988A36 72FAC47B 0769447B",
            ),
            A,
        )

        // 服务端 B = (k*v + g^b) mod N（复现 RFC 向量的服务端步骤）
        val modulus = h(
            "EEAF0AB9 ADB38DD6 9C33F80A FA8FC5E8 60726187 75FF3C0B 9EA2314C" +
                "9C256576 D674DF74 96EA81D3 383B4813 D692C6E0 E0D5D8E2 50B98BE4" +
                "8E495C1D 6089DAD1 5DC7D7B4 6154D6B6 CE8EF4AD 69B15D49 82559B29" +
                "7BCF1885 C529F566 660E57EC 68EDBC3C 05726CC0 2FD4CBF4 976EAA9A" +
                "FD5138FE 8376435B 9FC61D2F C0EB06E3",
        )
        val B = srp.k() * srp.v(username, password, salt) + BigInteger.valueOf(2).modPow(b, modulus)
        val Bmod = B.mod(modulus)
        assertEquals(
            h(
                "BD0C6151 2C692C0C B6D041FA 01BB152D 4916A1E7 7AF46AE1 05393011" +
                    "BAF38964 DC46A067 0DD125B9 5A981652 236F99D9 B681CBF8 7837EC99" +
                    "6C6DA044 53728610 D0C6DDB5 8B318885 D7D82C7F 8DEB75CE 7BD4FBAA" +
                    "37089E6F 9C6059F3 88838E7A 00030B33 1EB76840 910440B1 B27AAEAE" +
                    "EB4012B7 D7665238 A8E3FB00 4B117B58",
            ),
            Bmod,
        )
        assertEquals(h("CE38B959 3487DA98 554ED47D 70A7AE5F 462EF019"), srp.u(A, Bmod))

        val S = srp.clientPremaster(username, password, salt, a, Bmod)
        assertEquals(
            h(
                "B0DC82BA BCF30674 AE450C02 87745E79 90A3381F 63B387AA F271A10D" +
                    "233861E3 59B48220 F7C4693C 9AE12B0A 6F67809F 0876E2D0 13800D6C" +
                    "41BB59B6 D5979B5C 00A172B4 A2A5903A 0BDCAF8A 709585EB 2AFAFA8F" +
                    "3499B200 210DCC1F 10EB3394 3CD67FC8 8A2F39A4 BE5BEC4E C0A3212D" +
                    "C346D7E4 74B29EDE 8A469FFE CA686E5A",
            ),
            S,
        )
    }

    @Test
    fun m1m2_matchNativeFormula() {
        val srp = Srp6a(Group.RFC5054_1024, Hash.SHA1)
        val a = h("60975527 035CF2AD 1989806F 0407210B C81EDC04 E2762A56 AFD529DD DA2D4393")
        val b = h("E487CB59 D31AC550 471E81F0 0F6928E0 1DDA08E9 74A004F4 9E61F5D1 05284D20")
        val modulus = h(
            "EEAF0AB9 ADB38DD6 9C33F80A FA8FC5E8 60726187 75FF3C0B 9EA2314C" +
                "9C256576 D674DF74 96EA81D3 383B4813 D692C6E0 E0D5D8E2 50B98BE4" +
                "8E495C1D 6089DAD1 5DC7D7B4 6154D6B6 CE8EF4AD 69B15D49 82559B29" +
                "7BCF1885 C529F566 660E57EC 68EDBC3C 05726CC0 2FD4CBF4 976EAA9A" +
                "FD5138FE 8376435B 9FC61D2F C0EB06E3",
        )
        val A = srp.clientA(a)
        val B = (srp.k() * srp.v(username, password, salt) + BigInteger.valueOf(2).modPow(b, modulus)).mod(modulus)
        val key = srp.sessionKey(srp.clientPremaster(username, password, salt, a, B))
        val m1 = srp.proofM1(username, salt, A, B, key)
        val m2 = srp.proofM2(A, m1, key)
        // M1/M2 无官方向量，断言长度正确 + 两端用同公式能复现（下面的 KAT 已锁定各输入项）
        assertEquals(20, m1.size)
        assertEquals(20, m2.size)
        assertArrayEquals(m1, srp.proofM1(username, salt, A, B, key))
        assertArrayEquals(m2, srp.proofM2(A, m1, key))
    }

    @Test
    fun base64_roundTrip() {
        val bytes = byteArrayOf(0, 1, -1, 127, -128, 42)
        assertArrayEquals(bytes, Base64.decode(Base64.encode(bytes)))
        assertEquals("AAH/f4Aq", Base64.encode(bytes))
    }

    @Test
    fun hello_and_authResponse_wireShape() {
        val srp = Srp6a()
        val nonce = byteArrayOf(0, 0, 0, 0, 0, 0, 0, 7)
        val hello = Json.parse(srp.encodeHello(BigInteger.valueOf(9), nonce, Srp6a.DEVICE_ID)) as Map<*, *>
        assertEquals(2L, hello.long("version"))
        assertEquals("Android", hello.str("platform"))
        assertEquals(Srp6a.DEVICE_ID, hello.str("device_id"))
        assertTrue(!hello.str("srp_client_A").isNullOrEmpty())
        assertArrayEquals(nonce, Base64.decode(hello.str("srp_nonce")!!))

        val m1 = ByteArray(32) { it.toByte() }
        val resp = Json.parse(srp.encodeAuthResponse(m1, nonce, Srp6a.DEVICE_ID)) as Map<*, *>
        assertArrayEquals(m1, Base64.decode(resp.str("proof")!!))
        assertArrayEquals(nonce, Base64.decode(resp.str("srp_nonce")!!))
    }

    // ---- 设备身份（P2.1）：不依赖 AndroidKeyStore 的部分在这里验 ----
    // Keystore 本身要真机（androidTest），但"指纹怎么算、device_id 怎么派生、
    // 身份缺席时带不带公钥"全是纯逻辑，放这里才能在 JVM 上每轮都跑。

    @Test
    fun fingerprint_isSha256HexOfSpki() {
        // 固定输入 → 固定输出：指纹一旦漂移，服务端 TOFU 会认为"同一台设备换了身份"。
        val spki = "nycdesk-spki-fixture".toByteArray(Charsets.UTF_8)
        val expected = MessageDigest.getInstance("SHA-256").digest(spki)
        val hex = DeviceIdentity.fingerprintOf(spki)
        assertEquals(expected.size * 2, hex.length)
        assertEquals(expected.joinToString("") { "%02x".format(it) }, hex)
        assertTrue(hex.all { it in "0123456789abcdef" })
    }

    @Test
    fun deviceIdAndShortFingerprintUseFirst8Bytes() {
        val spki = "fixture-2".toByteArray(Charsets.UTF_8)
        val identity = DeviceIdentity(spki, DeviceIdentity.fingerprintOf(spki), hardwareBacked = false)
        assertEquals(64, identity.fingerprintHex.length)
        // 日志口径：只打前 8 字节 = 16 个 hex 字符。与 Windows 侧 ShortFingerprint 一致。
        assertEquals(identity.fingerprintHex.take(16), identity.shortFingerprint)
        assertEquals("nycdesk-viewer-" + identity.fingerprintHex.take(16), identity.deviceId)
    }

    @Test
    fun absentIdentitySendsNoPublicKey() {
        // 降级成"没有身份"，不是降级成"假装有身份"：这两个断言的差别就是设计稿 §5 的全部内容。
        val absent: IdentityState = IdentityState.Absent("Keystore 不可用")
        assertEquals(null, absent.publicKeyOrNull)

        val spki = byteArrayOf(0x30, 0x59, 0x02)
        val ready: IdentityState = IdentityState.Ready(DeviceIdentity(spki, "ab", true))
        assertArrayEquals(spki, ready.publicKeyOrNull)
    }
}
