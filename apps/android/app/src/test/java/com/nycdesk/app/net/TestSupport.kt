package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import org.junit.Assert.fail
import java.io.ByteArrayInputStream
import java.io.OutputStream
import java.math.BigInteger
import java.security.KeyPairGenerator
import java.security.PrivateKey
import java.security.Signature
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * 会话/写队列测试的公共夹具。
 *
 * 为什么单独一个文件（CREW 2026-12-01 的 dup 纪律）：这两段在 `SessionClientWriteThreadTest`
 * 与 `SessionFileQueueTest` 里逐字出现过一遍，受 dup 门禁的"复制粘贴"口径直接计费。
 * 抽出来之后它只算一份净增代码，而且"卡在 write 里"的语义只有一处实现 —— 两个测试对
 * "队列是怎么被顶满的"不会各自漂移。
 */

/**
 * 假输出流：记录每条帧**由哪条线程写进来**，可选在第一条帧上卡住以制造满队列。
 *
 * 卡住必须是"写线程卡在 write 里"——这正是真实场景（对端零窗口 / 链路半死）里
 * 队列被顶满的方式，只有这样才能验证队列满时的策略，而不是验证一个假想的满队列。
 */
internal class RecordingOutput(private val blockFirstWrite: Boolean = false) : OutputStream() {
    val writeThreads: MutableList<String> = Collections.synchronizedList(mutableListOf())
    val payloads: MutableList<String> = Collections.synchronizedList(mutableListOf())
    val firstWriteStarted = CountDownLatch(1)
    val releaseFirstWrite = CountDownLatch(1)

    override fun write(b: Int) = throw UnsupportedOperationException("帧必须整条写")

    override fun write(b: ByteArray, off: Int, len: Int) {
        val length = Framing.readLength(b.copyOfRange(off, off + Framing.HEADER_BYTES)).toInt()
        writeThreads += Thread.currentThread().name
        payloads += String(b, off + Framing.HEADER_BYTES, length, Charsets.UTF_8)
        if (blockFirstWrite && firstWriteStarted.count > 0L) {
            firstWriteStarted.countDown()
            releaseFirstWrite.await(5, TimeUnit.SECONDS)
        }
    }
}

/**
 * 文件相关的假出站口（FileSenderTest / FileTransferControllerTest / FileReceiverTest 共用）。
 *
 * 为什么抽到这里（CREW 2026-12-01 的 dup 纪律）：发送端与控制器两份用例原来各有一个几乎
 * 逐字相同的 `FileTransport` 实现，加上接收端就是第三份 —— 而"队列满 / 有输入排队 / 链路
 * 速率"这三个可控量必须处处同义，否则一条用例证的是 A 的节拍、另一条证的是 B 的节拍。
 *
 * `refuseBulk` / `refuseControl` 各自独立：真会话里 CONTROL 与 BULK 是两个队列，
 * 混成一个就分不出"写队列死了"与"只是大宗通道满了"。
 */
internal class TestFileTransport : FileTransport {
    // 归属：**只有被测对象（控制器 worker / 发送端）往这两个列表里追加**；用例侧只读。
    //
    // 为什么对外只给快照（2026-12-13 B5）：`Collections.synchronizedList` 只同步单个操作，
    // **遍历不在同步范围内** —— `control.any { ... }` / `first { ... }` 这类调用是「先拿迭代器、
    // 再逐个取」两步，worker 线程在中间追加就会抛 `ConcurrentModificationException`。
    // 这不是被测对象的缺陷，是夹具把「一个可变的跨线程集合」直接交给了读者：两个所有者。
    // 现在所有者唯一（写者持有 backing list，读者拿到的是不可变副本），用例里的写法一行都不用改。
    private val controlStore: MutableList<String> = Collections.synchronizedList(mutableListOf())
    private val bulkStore: MutableList<String> = Collections.synchronizedList(mutableListOf())

    /** 已发出的控制帧快照（副本，遍历安全）。 */
    val control: List<String>
        get() = synchronized(controlStore) { controlStore.toList() }

    /** 已发出的大宗帧快照（副本，遍历安全）。 */
    val bulk: List<String>
        get() = synchronized(bulkStore) { bulkStore.toList() }

    var refuseControl = false
    var refuseBulk = false
    var inputQueued = false
    var linkRate = 0L
    var closed = false

    override fun sendControl(json: String): Boolean {
        if (closed || refuseControl) return false
        controlStore += json
        return true
    }

    override fun sendBulk(json: String): Boolean {
        if (closed || refuseBulk) return false
        bulkStore += json
        return true
    }

    override fun inputPending(): Boolean = inputQueued

    override fun linkBytesPerSecond(): Long = linkRate

    fun controlJson(index: Int = 0): Map<*, *> = Json.parse(control[index]) as Map<*, *>

    fun chunks(): List<Map<*, *>> =
        bulk.map { Json.parse(it) as Map<*, *> }.filter { it.containsKey("crc32c") }

    fun doneMessages(): List<Map<*, *>> =
        bulk.map { Json.parse(it) as Map<*, *> }.filter { it.containsKey("ok") }
}

/**
 * 不连 socket 的会话夹具：假输出流 + 空输入流，用例结束必关客户端。
 *
 * 为什么抽出来：`SessionKeyframeReasonTest` 与 `SessionCursorChannelRequestTest` 都要
 * 「发一条控制消息 → 等它落到写线程 → 断言线上 JSON」，各自抄一遍 setup 会被 dup 门禁计费。
 */
internal fun <T> withRecordingClient(block: (SessionClient, RecordingOutput) -> T): T {
    val out = RecordingOutput()
    val client = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
    try {
        client.attachStreamsForTest(out, ByteArrayInputStream(ByteArray(0)))
        return block(client, out)
    } finally {
        client.close()
    }
}

/** 轮询等待；超时直接判失败并说清在等什么（不抛自己造的超时异常，免得被当成"被测对象超时"）。 */
/**
 * `src/test/resources/tls/selfsigned.pem` 的 SPKI pin。
 *
 * 为什么放在这里：四个用例都要"钉住这张自签叶子"（会话通道、可选 pin、按地址钉、回落），
 * 各写一份 `TlsPin.spkiPin(TlsTestServer.certificate(...))` 就是同一段夹具抄四遍。
 */
internal val SELF_SIGNED_PIN: String
    get() = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)

internal fun waitUntil(what: String, timeoutMs: Long = 5_000, condition: () -> Boolean) {
    val deadline = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < deadline) {
        if (condition()) return
        Thread.sleep(10)
    }
    fail("等待超时（${timeoutMs}ms）：$what")
}

/**
 * 内存源：内容按偏移生成（`(offset + i) and 0xFF`），不占几百 MB 的堆。
 *
 * 为什么两端都按偏移算而不是存一份字节数组：100 MB 级别的用例在 CI 机器上分配给测试的
 * 堆只有 512 MB，而"内容可重现"才是断言要的性质（块偏移、CRC、续传起点都只看它）。
 */
internal class MemorySource(
    override val size: Long,
    override val name: String = "big.bin",
) : FileSource {
    var closed = false
    var reads = 0

    override fun read(offset: Long, want: Int): ByteArray {
        reads++
        if (offset >= size) return ByteArray(0)
        val n = minOf(want.toLong(), size - offset).toInt()
        return ByteArray(n) { ((offset + it) and 0xFF).toByte() }
    }

    override fun close() {
        closed = true
    }
}

// ---------------------------------------------------------------------------
// 签名 manifest 的夹具（ManifestTrustTest 与 PinByAddressTest 共用）
// ---------------------------------------------------------------------------

/**
 * 一次性的签名密钥：私钥只在本进程内存里，不入库、不落盘（`docs/pin-manifest.md` §9）。
 *
 * 为什么放在公共夹具里：两条用例都要"现签一份 manifest"，各写一遍签名与 DER 归一，
 * 只要有一处漂移（高 S / DER 长度字节），失真的就不会是被测对象而是证据本身。
 */
internal class SigningKey {
    private val pair = KeyPairGenerator.getInstance("EC")
        .apply { initialize(ECGenParameterSpec("secp256r1")) }
        .generateKeyPair()
    val privateKey: PrivateKey = pair.private
    val spki: ByteArray = (pair.public as ECPublicKey).encoded

    fun entry(keyId: String) = ManifestTrust.Key(keyId, spki)
}

/** 一个端点。夹具从这里取值，测试与实现不各自拼一份字段名。 */
internal class ManifestEndpoint(
    val host: String,
    val port: Int,
    val pins: List<String>,
    val sessionPins: List<String> = emptyList(),
) {
    val addr: String get() = "$host:$port"
}

/** 现签的 manifest：文本 + 验它用的公钥表（公钥表只含这一把钥匙）。 */
internal class SignedManifest(
    val text: String,
    val keys: ManifestTrust.KeySet,
    val keyId: String,
    val signerSpki: ByteArray,
)

/**
 * 现签一份 manifest（签名由 [ManifestTrust.canonicalBytes] 的规范化结果算出来）。
 *
 * 签名必须归一成低 S（契约 §1.2 要求签发端归一、验签端拒绝高 S）：`SHA256withECDSA`
 * 会把 `(r,s)` 与 `(r,n-s)` 两种写法都给出来，任一签发工具（`manifesttool sign`）都要自己归一。
 */
internal fun signManifest(
    key: SigningKey,
    endpoints: List<ManifestEndpoint>,
    version: Long = 20261201,
    validFrom: String = "2026-11-01T00:00:00Z",
    validUntil: String = "2027-03-01T00:00:00Z",
    keyId: String = "nycd-test-2026a",
): SignedManifest {
    val unsigned = buildString {
        append("{\"schema\":1,\"version\":").append(version).append(",\"endpoints\":[")
        endpoints.forEachIndexed { index, endpoint ->
            if (index > 0) append(',')
            append("{\"host\":\"").append(endpoint.host).append("\",\"port\":").append(endpoint.port)
            append(",\"pins\":[").append(endpoint.pins.joinToString(",") { "\"$it\"" }).append("]")
            if (endpoint.sessionPins.isNotEmpty()) {
                append(",\"session_pins\":[")
                append(endpoint.sessionPins.joinToString(",") { "\"$it\"" })
                append("]")
            }
            append("}")
        }
        append("],\"valid_from\":\"").append(validFrom).append("\",\"valid_until\":\"")
        append(validUntil).append("\",\"signing_key_id\":\"").append(keyId).append("\"}")
    }
    val scope = ManifestTrust.canonicalBytes(EndpointConfig.parse(unsigned), keyId)
    val signature = hexOf(signLowS(key, scope))
    return SignedManifest(
        text = unsigned.removeSuffix("}") + ",\"signature\":\"$signature\"}",
        keys = ManifestTrust.KeySet(listOf(key.entry(keyId))),
        keyId = keyId,
        signerSpki = key.spki,
    )
}

internal fun hexOf(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it) }

/** 低 S 的 ECDSA-P256 签名（DER）。 */
private fun signLowS(key: SigningKey, scope: ByteArray): ByteArray {
    val signer = Signature.getInstance("SHA256withECDSA")
    signer.initSign(key.privateKey)
    signer.update(scope)
    val der = signer.sign()
    val (r, s) = parseDerSignature(der)
    val order = java.security.AlgorithmParameters.getInstance("EC")
        .apply { init(ECGenParameterSpec("secp256r1")) }
        .getParameterSpec(java.security.spec.ECParameterSpec::class.java)
        .order
    val half = order.shiftRight(1)
    return encodeDerSignature(r, if (s > half) order.subtract(s) else s)
}

private fun parseDerSignature(der: ByteArray): Pair<BigInteger, BigInteger> {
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
    fun integer(): BigInteger {
        require(byte() == 0x02) { "DER 里不是 INTEGER" }
        val size = length()
        val raw = der.copyOfRange(index, index + size)
        index += size
        return BigInteger(1, raw)
    }
    return integer() to integer()
}

private fun encodeDerSignature(r: BigInteger, s: BigInteger): ByteArray {
    fun integerBytes(value: BigInteger): ByteArray {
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
