package com.nycdesk.app.crypto

import com.nycdesk.app.protocol.Base64
import java.math.BigInteger
import java.security.MessageDigest

/**
 * SRP-6a 客户端（RFC 5054），纯 Kotlin 实现，字面对齐 native/common/src/crypto/srp6a.cpp。
 *
 * 公式（客户端，与 srp6a.cpp::SrpClientFinish 完全一致）：
 *   k = H(PAD(N) | PAD(g))                 // ComputeK
 *   x = H(s | H(I | ":" | P))              // ComputeX
 *   u = H(PAD(A) | PAD(B))                 // ComputeU
 *   S = (B - k*g^x mod N)^(a + u*x) mod N  // premaster
 *   K = H(PAD(S))                          // session key（注意 PAD 到 256B 再哈希）
 *   M1 = H(H(N)^H(g) | H(I) | s | PAD(A) | PAD(B) | K)   // ComputeProofM1
 *   M2 = H(PAD(A) | M1 | K)                // ComputeProofM2，用于验证服务端
 *
 * 关键纪律（来自 native 头注释与 srp6a.cpp）：
 *   - PAD = 定长 256 字节大端（RFC5054-2048 的 modulus_bytes）；KAT 用 1024 时定长 128 字节。
 *   - k 用的是 H(PAD(N)|PAD(g))，不是 RFC 原文 H(N|PAD(g))——native 实现即事实来源。
 *   - name_generator_xor = H(PAD(N)) XOR H(PAD(g))，逐字节异或后再进 M1。
 *   - u == 0 / B % N == 0 / (B - k*g^x) == 0 都必须中止（RFC 5054 安全条件）。
 */
class Srp6a(
    private val group: Group = Group.RFC5054_2048,
    private val hash: Hash = Hash.SHA256,
) {
    enum class Group(val modulusHex: String, val bytes: Int) {
        RFC5054_1024(
            "EEAF0AB9ADB38DD69C33F80AFA8FC5E86072618775FF3C0B9EA2314C" +
                "9C256576D674DF7496EA81D3383B4813D692C6E0E0D5D8E250B98BE4" +
                "8E495C1D6089DAD15DC7D7B46154D6B6CE8EF4AD69B15D4982559B29" +
                "7BCF1885C529F566660E57EC68EDBC3C05726CC02FD4CBF4976EAA9A" +
                "FD5138FE8376435B9FC61D2FC0EB06E3",
            128,
        ),
        RFC5054_2048(
            "AC6BDB41324A9A9BF166DE5E1389582FAF72B6651987EE07FC319294" +
                "3DB56050A37329CBB4A099ED8193E0757767A13DD52312AB4B03310D" +
                "CD7F48A9DA04FD50E8083969EDB767B0CF6095179A163AB3661A05FB" +
                "D5FAAAE82918A9962F0B93B855F97993EC975EEAA80D740ADBF4FF74" +
                "7359D041D5C33EA71D281E446B14773BCA97B43A23FB801676BD207A" +
                "436C6481F1D2B9078717461A5B9D32E688F87748544523B524B0D57D" +
                "5EA77A2775D2ECFA032CFBDBF52FB3786160279004E57AE6AF874E73" +
                "03CE53299CCC041C7BC308D82A5698F3A8D0C38271AE35F8E9DBFBB6" +
                "94B5C803D89F7AE435DE236D525F54759B65E372FCD68EF20FA7111F" +
                "9E4AFF73",
            256,
        ),
    }

    enum class Hash(val algorithm: String, val length: Int) {
        SHA1("SHA-1", 20),
        SHA256("SHA-256", 32),
    }

    private val n = BigInteger(group.modulusHex, 16)
    private val g = BigInteger.valueOf(2)
    private val modulusBytes = group.bytes
    private val hashLen = hash.length

    private fun sha(vararg parts: ByteArray): ByteArray {
        val md = MessageDigest.getInstance(hash.algorithm)
        parts.forEach { md.update(it) }
        return md.digest()
    }

    /** 大端定长补齐，等价 native PadTo：取低 modulusBytes 字节（高位补 0）。 */
    private fun pad(value: BigInteger, len: Int = modulusBytes): ByteArray {
        val raw = value.toByteArray()
        val out = ByteArray(len)
        val copy = minOf(len, raw.size)
        System.arraycopy(raw, raw.size - copy, out, len - copy, copy)
        return out
    }

    private fun big(bytes: ByteArray): BigInteger = BigInteger(1, bytes)

    fun k(): BigInteger = big(sha(pad(n), pad(g)))

    fun x(username: String, password: String, salt: ByteArray): BigInteger {
        val inner = sha((username + ":" + password).toByteArray(Charsets.UTF_8))
        return big(sha(salt, inner))
    }

    fun v(username: String, password: String, salt: ByteArray): BigInteger =
        g.modPow(x(username, password, salt), n)

    fun u(aPub: BigInteger, bPub: BigInteger): BigInteger {
        require(aPub > BigInteger.ZERO && bPub > BigInteger.ZERO) { "A/B 必须 > 0" }
        require(aPub < n && bPub < n) { "A/B 必须 < N" }
        val value = big(sha(pad(aPub), pad(bPub)))
        require(value != BigInteger.ZERO) { "u == 0，按 RFC 5054 必须中止" }
        return value
    }

    /** 客户端 A = g^a mod N。a 必须是 32 字节 CSPRNG 导出的正数。 */
    fun clientA(a: BigInteger): BigInteger = g.modPow(a, n)

    /**
     * 客户端共享秘密 S = (B - k*g^x)^(a + u*x) mod N。
     * 与 native ComputeClientPremaster 逐步一致（含 base==0 中止）。
     */
    fun clientPremaster(
        username: String,
        password: String,
        salt: ByteArray,
        a: BigInteger,
        serverB: BigInteger,
    ): BigInteger {
        require(serverB > BigInteger.ZERO && serverB < n) { "B 越界（0 或 >= N）" }
        val kk = k()
        val xx = x(username, password, salt)
        val uu = clientA(a).let { u(it, serverB) }
        val gx = g.modPow(xx, n)
        val base = serverB.subtract(kk.multiply(gx).mod(n)).mod(n)
        require(base != BigInteger.ZERO) { "B - k*g^x == 0，按 RFC 5054 必须中止" }
        val exponent = uu.multiply(xx).add(a)
        return base.modPow(exponent, n)
    }

    /** 会话密钥 K = H(PAD(S))，32 字节（SHA-256）或 20 字节（SHA-1 KAT）。 */
    fun sessionKey(premaster: BigInteger): ByteArray = sha(pad(premaster))

    private fun nameGeneratorXor(): ByteArray {
        val hn = sha(pad(n))
        val hg = sha(pad(g))
        return ByteArray(hashLen) { (hn[it].toInt() xor hg[it].toInt()).toByte() }
    }

    /** M1 = H(H(N)^H(g) | H(I) | s | PAD(A) | PAD(B) | K)。 */
    fun proofM1(
        username: String,
        salt: ByteArray,
        aPub: BigInteger,
        bPub: BigInteger,
        sessionKey: ByteArray,
    ): ByteArray = sha(
        nameGeneratorXor(),
        sha(username.toByteArray(Charsets.UTF_8)),
        salt,
        pad(aPub),
        pad(bPub),
        sessionKey,
    )

    /** M2 = H(PAD(A) | M1 | K)，客户端用它验证服务端是否是真宿主。 */
    fun proofM2(aPub: BigInteger, m1: ByteArray, sessionKey: ByteArray): ByteArray =
        sha(pad(aPub), m1, sessionKey)

    // ---- 会话 wire 构造 / 解析（裸 JSON，bytes 走 base64）----

    /**
     * HELLO（裸 JSON）：srp_client_A 与 srp_nonce 搭在 hello 上，
     * 因为 SRP-6a 必须客户端先交 A，服务端才算得出 B。
     */
    fun encodeHello(aPub: BigInteger, nonce8: ByteArray, deviceId: String): String {
        val obj = com.nycdesk.app.protocol.Json.obj(
            "version" to 2,
            "platform" to "Android",
            "capabilities" to listOf(com.nycdesk.app.protocol.FileMsg.CAP_FILE_TRANSFER),
            "device_id" to deviceId,
            "srp_client_A" to Base64.encode(pad(aPub)),
            "srp_nonce" to Base64.encode(nonce8),
        )
        return com.nycdesk.app.protocol.Json.stringify(obj)
    }

    /** AUTH_RESPONSE（裸 JSON）：proof = M1，回显 hello 里的 nonce 绑定同一次握手。 */
    fun encodeAuthResponse(m1: ByteArray, nonce8: ByteArray, deviceId: String): String =
        com.nycdesk.app.protocol.Json.stringify(
            com.nycdesk.app.protocol.Json.obj(
                "device_id" to deviceId,
                "proof" to Base64.encode(m1),
                "version" to 2,
                "srp_nonce" to Base64.encode(nonce8),
            ),
        )

    data class Challenge(val method: String, val salt: ByteArray, val serverB: BigInteger, val group: String)

    companion object {
        const val SRP_METHOD = "srp6a"
        const val SRP_GROUP = "rfc5054-2048"
        const val SRP_USERNAME = "nycdesk"
        const val DEVICE_ID = "nycdesk-android"
    }
}
