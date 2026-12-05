package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * P2P 线上格式的**跨语言**证据（NYCD-158）：Kotlin 的实现对着
 * `tests/fixtures/p2p_wire_vectors.json` 断言，native 侧有一条用例对着**同一份文件**断言。
 *
 * 为什么这样才算证据：两端各写一个"能解自己发的包"的实现，用例永远是绿的，真机上却一个
 * 字节都对不上。金标向量把"字节"抽成文件，任何一侧的字节序/偏移写错都会在那一侧先红。
 *
 * 文件找不到时**直接失败**（不是跳过）：夹具缺失时的绿等于没测。
 */
class P2pWireVectorsTest {
    private fun fixture(): String {
        val candidates = listOf(
            File("../../../tests/fixtures/p2p_wire_vectors.json"), // apps/android/app → repo 根
            File("tests/fixtures/p2p_wire_vectors.json"),
        )
        val file = candidates.firstOrNull { it.exists() }
        assertNotNull("找不到金标向量 tests/fixtures/p2p_wire_vectors.json", file)
        return file!!.readText()
    }

    private fun hex(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it) }

    private fun unhex(text: String): ByteArray =
        ByteArray(text.length / 2) { text.substring(it * 2, it * 2 + 2).toInt(16).toByte() }

    /** 从 JSON 里粗取（不引 JSON 依赖：这份文件是本仓库自产、结构固定）。 */
    private fun entries(key: String): List<String> {
        val text = fixture()
        val start = text.indexOf("\"$key\"")
        assertTrue("夹具里没有 $key", start >= 0)
        val open = text.indexOf('[', start)
        val close = text.indexOf(']', open)
        return text.substring(open + 1, close).split("},").map { it + "}" }.filter { it.contains("{") }
    }

    private fun field(entry: String, name: String): String {
        val key = "\"$name\":"
        val start = entry.indexOf(key)
        assertTrue("条目里没有 $name", start >= 0)
        return entry.substring(start + key.length).trim().trimStart('"').substringBefore('"').substringBefore(',').trim()
    }

    /** 20 字节流头：三种取值（含全 1 与高位 ack_bits）必须逐字节相同。 */
    @Test
    fun streamHeaderMatchesNativeVectors() {
        val vectors = entries("stream_header")
        assertEquals(3, vectors.size)
        for (entry in vectors) {
            val ticket = field(entry, "ticket").toULong(16).toLong()
            val seq = field(entry, "seq").toLong()
            val ack = field(entry, "ack").toLong()
            val bits = field(entry, "ack_bits").toULong(16).toLong()
            val encoded = P2pWire.encodeStreamHeader(ticket, seq, ack, bits)
            assertEquals(20, encoded.size)
            assertEquals("流头字节与 native 不一致（ticket=$ticket seq=$seq）", field(entry, "hex"), hex(encoded))

            val decoded = P2pWire.decodeStreamHeader(encoded)
            assertNotNull(decoded)
            assertEquals(ticket, decoded!!.ticket)
            assertEquals(seq, decoded.seq)
            assertEquals(ack, decoded.ack)
            assertEquals(bits, decoded.ackBits)
        }
    }

    /** 16 字节探测头：probe / ack / 大 token 三档逐字节相同，且解码按票过滤。 */
    @Test
    fun punchDatagramMatchesNativeVectors() {
        val vectors = entries("punch")
        assertEquals(3, vectors.size)
        for (entry in vectors) {
            val kind = field(entry, "kind").toInt()
            val token = field(entry, "token").toInt()
            val ticket = field(entry, "ticket").toULong(16).toLong()
            val encoded = P2pWire.encodePunchDatagram(kind, token, ticket)
            assertEquals(16, encoded.size)
            assertEquals("探测头字节与 native 不一致（kind=$kind token=$token）", field(entry, "hex"), hex(encoded))

            val decoded = P2pWire.decodePunchDatagram(encoded, expectedTicket = ticket)
            assertNotNull(decoded)
            assertEquals(kind, decoded!!.kind)
            assertEquals(token, decoded.token)
            assertEquals(ticket, decoded.ticket)
            // 票不对 = 别人的包，必须丢（与 native 的丢弃判据一致）。
            assertNull(P2pWire.decodePunchDatagram(encoded, expectedTicket = ticket + 1))
        }
    }

    /** Binding Request 的 20 字节与 native 的 BuildBindingRequest 逐字节相同。 */
    @Test
    fun stunBindingRequestMatchesNativeVector() {
        val text = fixture()
        val start = text.indexOf("\"stun_request\"")
        assertTrue(start >= 0)
        val block = text.substring(start)
        val txidHex = field(block, "txid")
        val hexExpected = field(block, "hex")
        val request = Stun.buildBindingRequest(unhex(txidHex))
        assertEquals(20, request.size)
        assertEquals(hexExpected, hex(request))
    }

    /**
     * 回包解析：一条**真的** (XOR-MAPPED-ADDRESS + OTHER-ADDRESS) 回包要解出映射与第二目标；
     * 类型/magic/txid 任一不对一律 null（杂包不许被当成映射）。
     */
    @Test
    fun bindingResponseParsesMappedAndOtherAddress() {
        val txid = unhex("0102030405060708090a0b0c")
        val mapped = "203.0.113.9"
        val mappedPort = 62011
        val other = "198.51.100.1"
        val otherPort = 3479
        fun addressAttr(type: Int, host: String, port: Int): ByteArray {
            val out = ByteArray(12)
            out[0] = ((type ushr 8) and 0xFF).toByte()
            out[1] = (type and 0xFF).toByte()
            out[2] = 0
            out[3] = 8
            out[4] = 0
            out[5] = 0x01
            val xport = port xor 0x2112
            out[6] = ((xport ushr 8) and 0xFF).toByte()
            out[7] = (xport and 0xFF).toByte()
            val parts = host.split(".").map { it.toLong() }
            val address = (parts[0] shl 24) or (parts[1] shl 16) or (parts[2] shl 8) or parts[3]
            val xaddr = address xor 0x2112A442L
            out[8] = ((xaddr ushr 24) and 0xFF).toByte()
            out[9] = ((xaddr ushr 16) and 0xFF).toByte()
            out[10] = ((xaddr ushr 8) and 0xFF).toByte()
            out[11] = (xaddr and 0xFF).toByte()
            return out
        }
        val attrs = addressAttr(Stun.ATTR_XOR_MAPPED_ADDRESS, mapped, mappedPort) +
            addressAttr(Stun.ATTR_OTHER_ADDRESS, other, otherPort)
        val response = ByteArray(20 + attrs.size)
        response[0] = 0x01
        response[1] = 0x01
        response[2] = 0
        response[3] = attrs.size.toByte()
        response[4] = 0x21.toByte()
        response[5] = 0x12.toByte()
        response[6] = 0xA4.toByte()
        response[7] = 0x42.toByte()
        System.arraycopy(txid, 0, response, 8, 12)
        System.arraycopy(attrs, 0, response, 20, attrs.size)

        val parsed = Stun.parseBindingResponse(response, expectedTxid = txid)
        assertNotNull(parsed)
        assertEquals(mapped, parsed!!.mapped!!.host)
        assertEquals(mappedPort, parsed.mapped!!.port)
        assertEquals(other, parsed.other!!.host)
        assertEquals(otherPort, parsed.other!!.port)
        // txid 不匹配 = 不是这次探测的回包
        assertNull(Stun.parseBindingResponse(response, expectedTxid = unhex("0c0b0a090807060504030201")))
        // 类型不对 = 杂包
        val notSuccess = response.copyOf()
        notSuccess[1] = 0x00
        assertNull(Stun.parseBindingResponse(notSuccess))
    }
}
