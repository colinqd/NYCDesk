package com.nycdesk.app.net.host

import com.nycdesk.app.crypto.Srp6a
import java.math.BigInteger
import java.security.MessageDigest
import java.security.SecureRandom

/**
 * SRP-6a **服务端**（RFC 5054 2048 位组），与 [Srp6a]（客户端）逐公式对齐。
 *
 * 客户端那一半（`crypto/Srp6a.kt`）已经在跑真会话（`SessionClient.srpHandshake`），
 * 这里只补服务端缺的那几个运算：
 *
 * ```
 * k  = H(PAD(N) | PAD(g))
 * v  = g^x mod N                          x = H(s | H(I|":"|P))
 * B  = k*v + g^b mod N
 * u  = H(PAD(A) | PAD(B))
 * S  = (A * v^u mod N)^b mod N
 * K  = H(PAD(S))
 * M1 = H(H(N)^H(g) | H(I) | s | PAD(A) | PAD(B) | K)   客户端证明
 * M2 = H(PAD(A) | M1 | K)                             服务端证明
 * ```
 *
 * 公式本身不在这里重写一遍：`k/x/v/u/sessionKey/proofM1/proofM2` 全部复用 [Srp6a] 的公开
 * 实现。本类只负责服务端特有的 `B/S` 与"验 M1、出 M2"的编排。这是刻意的——两份公式实现
 * 迟早会在 PAD、异或、参数顺序上各走一步，而症状是"配对码明明一致，握手失败"。
 *
 * 安全：
 * - 密码（配对码）只在本进程里，wire 上只出现 salt / A / B / M1 / M2；
 * - `u == 0`、`B == 0`、`S == 0` 都按 RFC 5054 中止；
 * - M1 比较用定长逐字节异或，不早退（避免计时侧信道）。
 */
class HostSrp(
    code: String,
    private val random: SecureRandom = SecureRandom(),
    private val group: Srp6a.Group = Srp6a.Group.RFC5054_2048,
) {

    /** 规范化后的配对码；空串在构造时拒绝——"没有码"不是一种可用的认证配置。 */
    private val password: String = normalize(code)

    init {
        require(password.isNotEmpty()) { "配对码为空：被控端必须用配对码认证" }
    }

    private val srp = Srp6a(group)
    private val n = BigInteger(group.modulusHex, 16)
    private val g = BigInteger.valueOf(2)
    private val modulusBytes = group.bytes

    private var salt: ByteArray = ByteArray(0)
    private var secretB: BigInteger = BigInteger.ZERO
    private var serverB: BigInteger = BigInteger.ZERO
    private var verifier: BigInteger = BigInteger.ZERO
    private var started = false
    private var finished = false

    /** 一次挑战里服务端需要发给客户端的东西。 */
    data class Challenge(val salt: ByteArray, val serverB: ByteArray)

    /** 一次验真的结果。[proofM2] 只在 [authenticated] 为 true 时有意义。 */
    data class Result(
        val authenticated: Boolean,
        val proofM2: ByteArray,
    )

    /**
     * 生成 salt 与 B。每个连接只允许调用一次；重复调用抛错（复用挑战等于允许重放）。
     *
     * salt 固定 16 字节（schema 注解），b 取 32 字节 CSPRNG 正数：
     * 指数长度不低于哈希长度即可（RFC 5054 §3）。
     */
    fun start(): Challenge {
        require(!started) { "SRP 挑战已经生成过，不能复用" }
        started = true
        salt = ByteArray(16).also { random.nextBytes(it) }
        val x = srp.x(Srp6a.SRP_USERNAME, password, salt)
        verifier = g.modPow(x, n)
        do {
            secretB = positiveRandom(32)
        } while (secretB >= n)
        serverB = srp.k().multiply(verifier).add(g.modPow(secretB, n)).mod(n)
        require(serverB != BigInteger.ZERO) { "B == 0，按 RFC 5054 必须中止" }
        return Challenge(salt = salt.copyOf(), serverB = pad(serverB))
    }

    /**
     * 校验客户端 M1 并生成 M2。
     *
     * @param clientA 客户端公钥 A（定长 256B，大端）；越界/为零按未认证处理，不抛。
     * @param clientProofM1 客户端证明（SHA-256 为 32B）；长度不符按未认证处理。
     */
    fun verify(clientA: ByteArray, clientProofM1: ByteArray): Result {
        check(started) { "必须先 start() 生成挑战" }
        check(!finished) { "SRP 已经验过一次，不能重复使用" }
        finished = true
        if (clientProofM1.size != SRP_HASH_BYTES) return Result(false, ByteArray(0))
        if (clientA.size != modulusBytes) return Result(false, ByteArray(0))

        val a = BigInteger(1, clientA)
        if (a <= BigInteger.ZERO || a >= n) return Result(false, ByteArray(0))
        val u = try {
            srp.u(a, serverB)
        } catch (_: IllegalArgumentException) {
            return Result(false, ByteArray(0))
        }
        val shared = a.multiply(verifier.modPow(u, n)).mod(n).modPow(secretB, n)
        if (shared == BigInteger.ZERO) return Result(false, ByteArray(0))
        val sessionKey = srp.sessionKey(shared)
        val expectedM1 = srp.proofM1(Srp6a.SRP_USERNAME, salt, a, serverB, sessionKey)
        // MessageDigest.isEqual 是 JDK 的定长比较实现（不早退）；自己写一份只会多一份要审的密码学。
        if (!MessageDigest.isEqual(expectedM1, clientProofM1)) return Result(false, ByteArray(0))
        return Result(true, srp.proofM2(a, expectedM1, sessionKey))
    }

    private fun positiveRandom(bytes: Int): BigInteger {
        val raw = ByteArray(bytes).also { random.nextBytes(it) }
        return BigInteger(1, raw).takeIf { it != BigInteger.ZERO } ?: positiveRandom(bytes)
    }

    /** 大端定长补齐（与 [Srp6a] 的 PAD 同一口径：modulus_bytes 定长）。 */
    private fun pad(value: BigInteger): ByteArray {
        val raw = value.toByteArray()
        val out = ByteArray(modulusBytes)
        val copy = minOf(modulusBytes, raw.size)
        System.arraycopy(raw, raw.size - copy, out, modulusBytes - copy, copy)
        return out
    }

    companion object {
        /** 线上常量：与 native `kSrpMethod` / `kSrpGroup` 逐字符一致。 */
        const val METHOD: String = "srp6a"
        const val GROUP: String = "rfc5054-2048"
        const val SRP_HASH_BYTES: Int = 32
        val SALT_BYTES: Int = 16

        /**
         * 与 native `NormalizePairCode` 逐字符一致：去空格与连字符、小写转大写。
         * 非法输入返回空串（"不能当码用"），由构造方的 `require` 拒绝。
         */
        fun normalize(raw: String): String {
            // 规范化只有一处实现（ConnectCode），这里只补"能不能当码用"的长度/字符集判定。
            val value = com.nycdesk.app.net.ConnectCode.normalize(raw)
            if (value.length != 6 && value.length != 8) return ""
            if (!value.all { it in 'A'..'Z' || it in '0'..'9' }) return ""
            return value
        }

        /** 测试与诊断用：SHA-256 摘要（不参与协议）。 */
        internal fun sha256(bytes: ByteArray): ByteArray =
            MessageDigest.getInstance("SHA-256").digest(bytes)
    }
}
