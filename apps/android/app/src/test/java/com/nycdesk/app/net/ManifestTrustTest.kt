package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File
import java.security.KeyPairGenerator
import java.security.Signature
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec

/**
 * 签名 manifest 的验签与取值（`docs/pin-manifest.md`）。
 *
 * 两条"必须有一份独立来源"的断言，缺了它们这组用例就只是在自证：
 *
 *  1. **跨语言对拍**：用 Go 侧生成的 `vector-v1.json`（固定的公钥、内容、签名字节）验签通过，
 *     并且本端算出的规范化字节与文件里的 `signing_scope_utf8` **逐字节相同**。
 *     三端各写一遍规范化，必然有人写歪——这条就是那个"歪了立刻红"的哨兵。
 *  2. **签名是现签的**：正例与反例的签名都由本进程现生成的 P-256 密钥签出，
 *     没有把任何私钥写进仓库（也不可能有：`docs/pin-manifest.md` §9 要求私钥离线）。
 */
class ManifestTrustTest {

    /**
     * 跨语言向量的位置。单测的工作目录是 app 模块目录，但不同 Gradle 版本/IDE 会差一层，
     * 所以按候选路径找一遍——**找不到就红**，绝不让"文件没读到"变成一条静默跳过的断言。
     */
    private val vectorDir: File = listOf(
        "../../../server/signaling/internal/pinmanifest/testdata",
        "../../server/signaling/internal/pinmanifest/testdata",
        "../../../../server/signaling/internal/pinmanifest/testdata",
    ).map { File(it) }.firstOrNull { File(it, "vector-v1.json").exists() }
        ?: throw IllegalStateException("找不到 pinmanifest 的跨语言向量文件（vector-v1.json）")

    // 向量文件的时间窗是 2026-12-01..2027-03-01；取窗口内固定时刻，不取"跑测当天"。
    private val nowInside = 1_796_083_200_000L
    private val nowExpired = 1_811_000_000_000L // 2027-05-25 之后

    // ---------------------------------------------------------------- 跨语言对拍

    @Test
    fun canonicalBytes_matchGoVectorByteForByte() {
        val vector = readVector("vector-v1.json")
        val scope = vector.signingScope.toByteArray(Charsets.UTF_8)
        val domain = "NYCDESK-PIN-MANIFEST-v1\u0000".toByteArray(Charsets.UTF_8)
        val canonicalInFile = String(scope, Charsets.UTF_8).removePrefix(String(domain, Charsets.UTF_8))
        val document = EndpointConfig.parse(vector.manifestText)
        val mine = ManifestTrust.canonicalBytes(document, vector.keyId)
        assertEquals(
            "规范化字节必须与 Go 侧逐字节一致（三端各写一遍，这条是唯一的对齐证据）",
            canonicalInFile,
            String(mine, Charsets.UTF_8).removePrefix(String(domain, Charsets.UTF_8)),
        )
    }

    @Test
    fun verify_acceptsGoVectorAndReportsKeyId() {
        val vector = readVector("vector-v1.json")
        val keys = ManifestTrust.KeySet(listOf(vector.key()))
        val verified = ManifestTrust.verify(vector.manifestText.toByteArray(), keys, nowInside)
        assertEquals("nycd-test-vector-1", verified.keyId)
        assertEquals(1, verified.endpoint.pins.size)
        assertEquals("signal.aisvr.asia", verified.endpoint.host)
    }

    @Test
    fun verify_acceptsVectorWithSessionPins() {
        val vector = readVector("vector-v2-session-pins.json")
        val keys = ManifestTrust.KeySet(listOf(vector.key()))
        val verified = ManifestTrust.verify(vector.manifestText.toByteArray(), keys, nowInside)
        assertTrue("v2 向量的 session_pins 要原样解析出来", verified.endpoint.sessionPins.isNotEmpty())
    }

    // ---------------------------------------------------------------- 正例：现签的 manifest

    @Test
    fun verify_acceptsFreshlySignedManifest() {
        val fixture = fixture()
        val verified = ManifestTrust.verify(fixture.signed.toByteArray(), fixture.keySet, nowInside)
        assertEquals(fixture.keyId, verified.keyId)
        assertEquals(listOf(fixture.pin), verified.endpoint.pins)
        assertEquals(20261201L, verified.version)
    }

    // ---------------------------------------------------------------- 反例四条

    @Test
    fun verify_rejectsTamperedContent() {
        val fixture = fixture()
        val tampered = fixture.signed.replace(fixture.pin, "b".repeat(64))
        assertFailure(ManifestTrust.Failure.BAD_SIGNATURE) {
            ManifestTrust.verify(tampered.toByteArray(), fixture.keySet, nowInside)
        }
    }

    @Test
    fun verify_rejectsExpiredManifest() {
        val fixture = fixture(validUntil = "2026-12-10T00:00:00Z")
        assertFailure(ManifestTrust.Failure.WINDOW) {
            ManifestTrust.verify(fixture.signed.toByteArray(), fixture.keySet, nowExpired)
        }
    }

    @Test
    fun verify_rejectsUnknownKeyId() {
        val fixture = fixture()
        val otherKey = ManifestTrust.KeySet(listOf(ManifestTrust.Key("nycd-other", fixtureKey.spki)))
        assertFailure(ManifestTrust.Failure.UNKNOWN_KEY) {
            ManifestTrust.verify(fixture.signed.toByteArray(), otherKey, nowInside)
        }
    }

    @Test
    fun verify_rejectsRevokedKeyEvenWithValidSignature() {
        val fixture = fixture()
        val revoked = ManifestTrust.KeySet(
            listOf(ManifestTrust.Key(fixture.keyId, fixture.spki)),
            mapOf(fixture.keyId to 20261201L),
        )
        assertFailure(ManifestTrust.Failure.KEY_REVOKED) {
            ManifestTrust.verify(fixture.signed.toByteArray(), revoked, nowInside)
        }
    }

    @Test
    fun verify_rejectsUnsignedDocument() {
        val fixture = fixture()
        val unsigned = fixture.signed.replace(Regex(",\"signature\":\"[0-9a-f]+\""), "")
        assertFailure(ManifestTrust.Failure.UNSIGNED) {
            ManifestTrust.verify(unsigned.toByteArray(), fixture.keySet, nowInside)
        }
    }

    @Test
    fun verify_rejectsDuplicateKey() {
        val fixture = fixture()
        // 攻击面：验签看到 version=20261201，解析后生效的是 version=1。
        val duplicated = fixture.signed.replace("\"version\":20261201", "\"version\":20261201,\"version\":1")
        assertFailure(ManifestTrust.Failure.MALFORMED) {
            ManifestTrust.verify(duplicated.toByteArray(), fixture.keySet, nowInside)
        }
    }

    @Test
    fun verify_rejectsUnknownField() {
        val fixture = fixture()
        val extra = fixture.signed.replace("\"schema\":1", "\"schema\":1,\"manifest_rev\":2")
        assertFailure(ManifestTrust.Failure.MALFORMED) {
            ManifestTrust.verify(extra.toByteArray(), fixture.keySet, nowInside)
        }
    }

    // ---------------------------------------------------------------- 取值与回退

    @Test
    fun resolve_withoutManifestFailsClosed() {
        val dir = tempDir()
        val fixture = fixture()
        assertFailure(ManifestTrust.Failure.NO_VERIFIED_MANIFEST) {
            ManifestTrust.resolve(nowInside, options(dir, fixture.keySet))
        }
    }

    @Test
    fun resolve_devTrustOnlyWhenNothingExists() {
        val dir = tempDir()
        val fixture = fixture()
        val resolved = ManifestTrust.resolve(
            nowInside,
            options(dir, fixture.keySet, devTrust = true, devDocument = DevTrust.DEV_DOCUMENT),
        )
        assertEquals(ManifestTrust.Source.DEV_TRUST, resolved.source)
        assertTrue(resolved.pins.isNotEmpty())
    }

    @Test
    fun resolve_devTrustRefusedWhenManifestExistsButFails() {
        val dir = tempDir()
        val fixture = fixture()
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(
            fixture.signed.replace(fixture.pin, "b".repeat(64)),
        )
        assertFailure(ManifestTrust.Failure.NO_VERIFIED_MANIFEST) {
            ManifestTrust.resolve(
                nowInside,
                options(dir, fixture.keySet, devTrust = true, devDocument = DevTrust.DEV_DOCUMENT),
            )
        }
    }

    @Test
    fun resolve_prefersCandidateAndPersistsLastGood() {
        val dir = tempDir()
        val fixture = fixture()
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(fixture.signed)
        val resolved = ManifestTrust.resolve(nowInside, options(dir, fixture.keySet))
        assertEquals(ManifestTrust.Source.CANDIDATE, resolved.source)
        assertNull(resolved.rejected)
        assertTrue(
            "候选通过后必须落盘副本，否则下一次没有回退源",
            File(dir, TrustResolver.LAST_GOOD_FILE_NAME).exists(),
        )
    }

    @Test
    fun resolve_fallsBackToLastGoodAndKeepsRejection() {
        val dir = tempDir()
        val fixture = fixture()
        File(dir, TrustResolver.LAST_GOOD_FILE_NAME).writeText(fixture.signed)
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(
            fixture.signed.replace(fixture.pin, "b".repeat(64)),
        )
        val resolved = ManifestTrust.resolve(nowInside, options(dir, fixture.keySet))
        assertEquals(ManifestTrust.Source.LAST_GOOD, resolved.source)
        assertTrue("候选被拒的原因必须带出来", resolved.rejected != null)
    }

    @Test
    fun resolve_rejectsRollbackCandidate() {
        val dir = tempDir()
        val newer = fixture(version = 20270101)
        File(dir, TrustResolver.LAST_GOOD_FILE_NAME).writeText(newer.signed)
        val older = fixture(version = 20261201, pin = "c".repeat(64))
        File(dir, EndpointConfig.CONFIG_FILE_NAME).writeText(older.signed)
        val resolved = ManifestTrust.resolve(nowInside, options(dir, older.keySet))
        assertEquals(ManifestTrust.Source.LAST_GOOD, resolved.source)
        assertTrue(resolved.rejected!!.message!!.contains("低于已接受"))
    }

    @Test
    fun resolve_withoutKeyringRefuses() {
        val dir = tempDir()
        assertFailure(ManifestTrust.Failure.NO_KEYRING) {
            ManifestTrust.resolve(nowInside, options(dir, ManifestTrust.KeySet(emptyList())))
        }
    }

    // ---------------------------------------------------------------- 握手侧：pin 是信任锚

    @Test
    fun trustManagers_refuseEmptyPins() {
        try {
            TlsPin.trustManagers(emptyList())
            fail("没有 pin 时必须直接拒绝：那正是静默接受任意证书的入口")
        } catch (e: IllegalArgumentException) {
            assertTrue(e.message!!.contains("不能为空"))
        }
    }

    // ---------------------------------------------------------------- 夹具

    private class Fixture(
        val signed: String,
        val keySet: ManifestTrust.KeySet,
        val keyId: String,
        val pin: String,
        /** 签发这把夹具用的公钥 SPKI：用来构造"表里有别的 key_id"的形态。 */
        val spki: ByteArray,
    )

    /** 一次性生成签名密钥；私钥只在本进程内存里，不入库、不落盘（契约 §9）。 */
    private class FixtureKey {
        private val pair = KeyPairGenerator.getInstance("EC")
            .apply { initialize(ECGenParameterSpec("secp256r1")) }
            .generateKeyPair()
        val privateKey = pair.private
        val spki: ByteArray = (pair.public as ECPublicKey).encoded
    }

    private val fixtureKey = FixtureKey()

    private fun fixture(
        version: Long = 20261201,
        pin: String = "a".repeat(64),
        validUntil: String = "2027-03-01T00:00:00Z",
        keyId: String = "nycd-test-2026a",
    ): Fixture {
        val keyId_ = keyId
        val key = ManifestTrust.Key(keyId_, fixtureKey.spki)
        val unsigned = """{"schema":1,"version":$version,"endpoints":[{"host":"127.0.0.1",""" +
            """"port":3443,"pins":["$pin"]}],"valid_from":"2026-11-01T00:00:00Z",""" +
            """"valid_until":"$validUntil","signing_key_id":"$keyId_"}"""
        val document = EndpointConfig.parse(unsigned)
        val scope = ManifestTrust.canonicalBytes(document, keyId_)
        val signature = hex(signLowS(scope))
        val signed = unsigned.removeSuffix("}") + ",\"signature\":\"$signature\"}"
        return Fixture(signed, ManifestTrust.KeySet(listOf(key)), keyId_, pin, fixtureKey.spki)
    }

    /**
     * 签一个**低 S** 的 ECDSA 签名。
     *
     * `SHA256withECDSA` 不归一 s（`(r,s)` 与 `(r,n-s)` 都合法），而契约 §1.2 要求签发端归一、
     * 验签端拒绝高 S——否则同一份内容有两种合法字节表示。所以夹具在这里自己归一，
     * 这正是任何一个合规签发工具（`manifesttool sign`）要做的事。
     */
    private fun signLowS(scope: ByteArray): ByteArray {
        val signer = Signature.getInstance("SHA256withECDSA")
        signer.initSign(fixtureKey.privateKey)
        signer.update(scope)
        val der = signer.sign()
        val (r, s) = parseDer(der)
        val order = java.security.spec.ECParameterSpec::class.java.let {
            java.security.AlgorithmParameters.getInstance("EC")
                .apply { init(ECGenParameterSpec("secp256r1")) }
                .getParameterSpec(java.security.spec.ECParameterSpec::class.java)
                .order
        }
        val half = order.shiftRight(1)
        val normalized = if (s > half) order.subtract(s) else s
        return encodeDer(r, normalized)
    }

    private fun parseDer(der: ByteArray): Pair<java.math.BigInteger, java.math.BigInteger> {
        var index = 0
        fun byte(): Int = der[index++].toInt() and 0xFF
        fun length(): Int {
            val first = byte()
            if (first < 0x80) return first
            var value = 0
            repeat(first and 0x7F) { value = (value shl 8) or byte() }
            return value
        }
        require(byte() == 0x30) { "DER 不是 SEQUENCE" }
        length()
        fun integer(): java.math.BigInteger {
            require(byte() == 0x02) { "DER 里不是 INTEGER" }
            val size = length()
            val raw = der.copyOfRange(index, index + size)
            index += size
            return java.math.BigInteger(1, raw)
        }
        return integer() to integer()
    }

    private fun encodeDer(r: java.math.BigInteger, s: java.math.BigInteger): ByteArray {
        fun integerBytes(value: java.math.BigInteger): ByteArray {
            val raw = value.toByteArray()
            return if (raw.size > 33) raw.copyOfRange(raw.size - 33, raw.size) else raw
        }
        val rBytes = integerBytes(r)
        val sBytes = integerBytes(s)
        val body = 2 + rBytes.size + 2 + sBytes.size
        fun lengthBytes(total: Int): ByteArray =
            if (total < 0x80) byteArrayOf(total.toByte()) else byteArrayOf(0x81.toByte(), total.toByte())
        return byteArrayOf(0x30) + lengthBytes(body) +
            byteArrayOf(0x02) + lengthBytes(rBytes.size) + rBytes +
            byteArrayOf(0x02) + lengthBytes(sBytes.size) + sBytes
    }

    private fun options(
        dir: File,
        keys: ManifestTrust.KeySet,
        devTrust: Boolean = false,
        devDocument: String? = null,
    ) = ManifestTrust.Options(
        manifestPath = File(dir, EndpointConfig.CONFIG_FILE_NAME),
        storePath = File(dir, TrustResolver.LAST_GOOD_FILE_NAME),
        bundled = null,
        keys = keys,
        devTrust = devTrust,
        devDocument = devDocument,
    )

    private fun assertFailure(expected: ManifestTrust.Failure, block: () -> Unit) {
        try {
            block()
            fail("必须失败，且分类为 $expected")
        } catch (e: ManifestTrust.TrustException) {
            assertEquals("失败分类必须是 $expected，实际 ${e.failure}（${e.message}）", expected, e.failure)
        }
    }

    private fun tempDir(): File =
        File.createTempFile("nycd-manifest", "").let {
            it.delete()
            it.mkdirs()
            it
        }

    private fun hex(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it) }

    private class Vector(
        val keyId: String,
        val manifestText: String,
        val signingScope: String,
        val spkiHex: String,
    ) {
        fun key(): ManifestTrust.Key = ManifestTrust.Key(keyId, hexToBytes(spkiHex))
    }

    private fun readVector(name: String): Vector {
        val text = File(vectorDir, name).readText()
        val root = MiniJson.parse(text) as Map<*, *>
        val manifest = root["manifest"] as Map<*, *>
        val manifestText = stringify(manifest)
        return Vector(
            keyId = root["key_id"] as String,
            manifestText = manifestText,
            signingScope = root["signing_scope_utf8"] as String,
            spkiHex = root["public_key_spki_hex"] as String,
        )
    }

    /** 向量里的 `manifest` 子对象原样写回一份文本：验签入口收的是字节，不是对象。 */
    private fun stringify(value: Any?): String = when (value) {
        null -> "null"
        is String -> "\"" + value.replace("\\", "\\\\").replace("\"", "\\\"") + "\""
        is Number -> value.toString()
        is Boolean -> value.toString()
        is Map<*, *> -> value.entries.joinToString(",", "{", "}") { (k, v) ->
            "\"" + (k as String) + "\":" + stringify(v)
        }
        is List<*> -> value.joinToString(",", "[", "]") { stringify(it) }
        else -> throw IllegalArgumentException("unsupported: $value")
    }

    companion object {
        private fun hexToBytes(text: String): ByteArray {
            val out = ByteArray(text.length / 2)
            for (index in out.indices) {
                out[index] = text.substring(index * 2, index * 2 + 2).toInt(16).toByte()
            }
            return out
        }
    }
}
