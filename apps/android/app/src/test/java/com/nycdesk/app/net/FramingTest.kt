package com.nycdesk.app.net

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class FramingTest {

    @Test
    fun appendFrame_usesLittleEndianLengthPrefix() {
        val frame = Framing.appendFrame("abc".toByteArray())
        assertArrayEquals(byteArrayOf(3, 0, 0, 0, 'a'.code.toByte(), 'b'.code.toByte(), 'c'.code.toByte()), frame)
        assertEquals(3L, Framing.readLength(frame))
    }

    @Test(expected = IllegalArgumentException::class)
    fun appendFrame_rejectsOversizeWithoutWriting() {
        Framing.appendFrame(ByteArray(Framing.MAX_MESSAGE_BYTES + 1))
    }

    @Test
    fun reader_handlesSplitAndCoalescedFrames() {
        val reader = FrameReader()
        val f1 = Framing.appendFrame("one".toByteArray())
        val f2 = Framing.appendFrame("two".toByteArray())
        val stream = f1 + f2

        // 半包：先喂 2 字节帧头 + 1 字节载荷，不应吐帧
        assertEquals(0, reader.feed(stream.copyOfRange(0, 3)).size)
        // 补齐第一帧 + 第二帧的一部分
        val mid = reader.feed(stream.copyOfRange(3, f1.size + 2))
        assertEquals(1, mid.size)
        assertEquals("one", String(mid[0]))
        // 剩余吐出第二帧
        val tail = reader.feed(stream.copyOfRange(f1.size + 2, stream.size))
        assertEquals(1, tail.size)
        assertEquals("two", String(tail[0]))
        assertFalse(reader.broken)
    }

    @Test
    fun reader_emptyPayloadIsValidHeartbeat() {
        val reader = FrameReader()
        val frames = reader.feed(Framing.appendFrame(ByteArray(0)))
        assertEquals(1, frames.size)
        assertEquals(0, frames[0].size)
    }

    @Test
    fun reader_oversizeIsPermanentlyBrokenUntilReset() {
        val reader = FrameReader(maxMessageBytes = 4)
        val bad = byteArrayOf(5, 0, 0, 0) // 声明 5 > 上限 4
        assertTrue(reader.feed(bad).isEmpty())
        assertTrue(reader.broken)
        assertTrue(reader.feed(Framing.appendFrame("ok".toByteArray())).isEmpty())
        reader.reset()
        assertFalse(reader.broken)
        assertEquals(1, reader.feed(Framing.appendFrame("ok".toByteArray())).size)
    }
}

/**
 * 端点配置（`docs/endpoint-config.md`）的解析与三级优先级。
 *
 * 为什么并进本文件而不是新开 `EndpointConfigTest.kt`：仓库的复制门禁按「重复 token 绝对量」
 * 设硬闸（当前余量只有几百 token），新开测试文件的骨架（import、常量、setup）会把余量再压一截
 * 却不带来任何新断言。同包同文件不影响可读性：类名已经把职责说清楚。
 */
class EndpointConfigTest {
    private val pinA = "7a6707d8933ea52dd50cdce1429746d8fa1b354332caf4012341e2224faddc80"
    private val pinB = "a".repeat(64)
    // 2026-12-01T00:00:00Z：落在内置默认 valid_from..valid_until 之内（不取"跑测当天"，否则哪天跑哪天红）。
    private val now = 1_796_083_200_000L

    private fun doc(endpoint: String) =
        """{"schema":1,"version":20261126,"endpoints":[$endpoint],""" +
            """"valid_from":"2026-11-26T00:00:00Z","valid_until":"2027-02-26T00:00:00Z",""" +
            """"signing_key_id":null,"signature":null}"""

    private fun ep(host: String, port: Any, pins: List<String>, sessionPins: List<String>? = null) =
        """{"host":"$host","port":$port,"pins":[${pins.joinToString(",") { "\"$it\"" }}]""" +
            if (sessionPins == null) {
                "}"
            } else {
                ""","session_pins":[${sessionPins.joinToString(",") { "\"$it\"" }}]}"""
            }

    // 会话身份是**另一个字段**：缺省时为空，绝不拿信令的 pins 顶替（那是另一张证书）。
    @Test
    fun parse_sessionPins_areSeparateFromSignalingPins() {
        val onlySignaling = EndpointConfig.parse(doc(ep("a.example.com", 3000, listOf(pinA))))
            .endpoints.single()
        assertEquals(listOf(pinA), onlySignaling.pins)
        assertEquals(emptyList<String>(), onlySignaling.sessionPins)

        val both = EndpointConfig.parse(
            doc(ep("a.example.com", 3000, listOf(pinA), listOf(pinB.uppercase()))),
        ).endpoints.single()
        assertEquals(listOf(pinA), both.pins)
        assertEquals(listOf(pinB), both.sessionPins)
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun parse_rejectsBadSessionPins() {
        EndpointConfig.parse(doc(ep("a.example.com", 3000, listOf(pinA), listOf("not-a-pin"))))
    }

    // 用户层只写地址时，会话身份按**同名字段**继承配置层——**且只在同一地址上**继承（NYCD-143）。
    @Test
    fun resolve_sessionPinsInheritWithinSameFieldAndOnlyForTheSameAddress() {
        val fileText = doc(ep("file.example.com", 4000, listOf(pinA), listOf(pinB)))
        val sameAddr = EndpointConfig.resolve(
            now,
            fileText,
            "endpoint.json",
            EndpointConfig.Endpoint(host = "file.example.com", port = 4000),
        )
        assertEquals(listOf(pinB), sameAddr.endpoint.sessionPins)
        assertEquals(EndpointConfig.Source.FILE, sameAddr.sessionPinSource)

        // 换了地址：被控端跟着换，会话证书也换——把旧那条继承过来只会得到一条看不懂的
        // TLS_PIN_MISMATCH（会话身份也在这一条规则里，和信令的 pins 同源）。
        val moved = EndpointConfig.resolve(
            now,
            fileText,
            "endpoint.json",
            EndpointConfig.Endpoint(host = "user.example.com", port = 5000),
        )
        assertTrue("换了地址之后会话 pin 不许跟过来：${moved.endpoint.sessionPins}", moved.endpoint.sessionPins.isEmpty())
        assertEquals(EndpointConfig.Source.NONE, moved.sessionPinSource)

        // 内置默认**只给地址，不给身份**（W1.5）：身份只能来自验签通过的 manifest。
        // 这条断言的用途是防止有人"顺手"把开发 pin 又写回内置层——那会让
        // "没有下发配置"与"下发了开发配置"在客户端眼里变成同一件事。
        val bundled = EndpointConfig.resolve(now, null)
        assertEquals("100.27.204.28", bundled.endpoint.host)
        assertTrue(bundled.endpoint.pins.isEmpty())
        assertTrue(bundled.endpoint.sessionPins.isEmpty())
        // 内置默认层没有身份，来源就是 none —— 报 BUNDLED 会让界面看起来"有身份可用"。
        assertEquals(EndpointConfig.Source.NONE, bundled.sessionPinSource)
        assertEquals(EndpointConfig.Source.NONE, bundled.pinSource)
    }

    // 解析合法：pin 大小写归一 + 去重，签名字段原样接受但既不验签也不报错。
    @Test
    fun parse_acceptsDocumentAndNormalisesPins() {
        val parsed = EndpointConfig.parse(doc(ep("signal.aisvr.asia", 3000, listOf(pinB.uppercase(), pinA, pinA))))
        assertEquals(1L, parsed.schema)
        assertEquals(20261126L, parsed.version)
        val only = parsed.endpoints.single()
        assertEquals("signal.aisvr.asia", only.host)
        assertEquals(3000, only.port)
        assertEquals(listOf(pinB, pinA), only.pins)
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun parse_rejectsMoreThanMaxPins() {
        assertEquals(4, EndpointConfig.MAX_PINS)
        EndpointConfig.parse(doc(ep("a.example.com", 3000, listOf(pinA, pinB, pinA, pinB, pinA))))
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun parse_rejectsPortOutOfRange() {
        EndpointConfig.parse(doc(ep("a.example.com", 65536, listOf(pinA))))
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun parse_rejectsMissingHost() {
        EndpointConfig.parse(doc("""{"port":3000,"pins":["$pinA"]}"""))
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun parse_rejectsHostWithScheme() {
        EndpointConfig.parse(doc(ep("https://signal.aisvr.asia", 3000, listOf(pinA))))
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun checkWindow_rejectsExpiredDocument() {
        val expired = doc(ep("old.example.com", 3000, listOf(pinA)))
            .replace("\"valid_until\":\"2027-02-26T00:00:00Z\"", "\"valid_until\":\"2026-11-01T00:00:00Z\"")
        EndpointConfig.checkWindow(EndpointConfig.parse(expired), now)
    }

    /**
     * 内置默认必须是**生产**端点（NYCD-62 部署：100.27.204.28:8443）。用户装完只需输 6 位
     * 配对码，端点/端口不该再手填。
     *
     * 为什么这条要钉死：内置地址写错时的表现是「连不上」，与「服务端没起/网络不通」完全
     * 分不开；而换地址/换证书（换 pin）都要同步改这里并留痕，否则用户看到的是
     * `TLS_PIN_MISMATCH`。**内置的仍然只有地址，没有身份**：pin 只能来自验签 manifest。
     */
    @Test
    fun bundled_default_is_production_endpoint() {
        val bundled = EndpointConfig.resolve(now, null)
        assertEquals(EndpointConfig.Source.BUNDLED, bundled.source)
        assertEquals("100.27.204.28", bundled.endpoint.host)
        assertEquals(8443, bundled.endpoint.port)
        assertEquals("100.27.204.28:8443", bundled.endpoint.addr)
        assertTrue(bundled.endpoint.pins.isEmpty())
        // 内置文档自己也要在有效窗口内，否则"出厂即过期"——用户装完就报「没有可用端点」。
        EndpointConfig.checkWindow(EndpointConfig.parseBundled(), now)
    }

    // 用户手填覆盖优先于内置（高级用户的逃生口）：地址与端口都跟着用户走。
    @Test
    fun user_override_beats_bundled_default() {
        val overridden = EndpointConfig.resolve(
            now, null, EndpointConfig.CONFIG_FILE_NAME, EndpointConfig.Endpoint("10.0.0.9", 9000),
        )
        assertEquals(EndpointConfig.Source.USER, overridden.source)
        assertEquals("10.0.0.9:9000", overridden.endpoint.addr)
    }

    // 三级优先级：内置默认 < 本地配置 < 用户填写。身份**只跟地址走**（NYCD-143）：
    // 用户层写的是配置里那条端点，就继承它的 pins；写了别的地址，就不继承并点名那条身份属于谁。
    @Test
    fun resolve_prefersFileThenUserAndInheritsPinsOnlyForTheSameAddress() {
        val fromBundled = EndpointConfig.resolve(now, null)
        assertEquals(EndpointConfig.Source.BUNDLED, fromBundled.source)
        assertEquals("100.27.204.28:8443", fromBundled.endpoint.addr)

        val fileText = doc(ep("file.example.com", 4000, listOf(pinB)))
        val fromFile = EndpointConfig.resolve(now, fileText, "endpoint.json")
        assertEquals(EndpointConfig.Source.FILE, fromFile.source)
        assertEquals("file.example.com:4000", fromFile.endpoint.addr)

        val sameAddr = EndpointConfig.resolve(
            now, fileText, "endpoint.json", EndpointConfig.Endpoint("file.example.com", 4000),
        )
        assertEquals(listOf(pinB), sameAddr.endpoint.pins)
        assertEquals(EndpointConfig.Source.FILE, sameAddr.pinSource)
        assertNull(sameAddr.identityElsewhere)

        val moved = EndpointConfig.resolve(
            now, fileText, "endpoint.json", EndpointConfig.Endpoint("user.example.com", 5000),
        )
        assertEquals(EndpointConfig.Source.USER, moved.source)
        assertEquals("user.example.com:5000", moved.endpoint.addr)
        assertTrue("改了地址之后配置层的身份不许跟过来：${moved.endpoint.pins}", moved.endpoint.pins.isEmpty())
        assertEquals(EndpointConfig.Source.NONE, moved.pinSource)
        assertEquals("那条身份属于谁要能点名", "file.example.com:4000", moved.identityElsewhere)
        assertTrue(moved.identityElsewhereNote!!.contains("file.example.com:4000"))
    }

    @Test(expected = EndpointConfig.ConfigException::class)
    fun resolve_doesNotSilentlyFallBackToBundled() {
        // 配置文件存在但坏了：必须报错，而不是悄悄用内置默认（运维的笔误会被吞掉）。
        EndpointConfig.resolve(now, """{"schema":2,"version":1,"endpoints":[],"valid_until":"2027-01-01T00:00:00Z"}""")
    }

    // 持久化：用户层写盘后再读回，重启仍是同一个地址（SharedPreferences 里存的就是这个串）。
    @Test
    fun userLayer_roundTripsAcrossRestart() {
        val written = EndpointConfig.encodeUserLayer(EndpointConfig.Endpoint("user.example.com", 5000))
        val restored = EndpointConfig.decodeUserLayer(written)!!
        val resolved = EndpointConfig.resolve(now, null, "endpoint.json", restored)
        assertEquals(EndpointConfig.Source.USER, resolved.source)
        assertEquals("user.example.com:5000", resolved.endpoint.addr)
        assertEquals(null, EndpointConfig.decodeUserLayer(null))
    }
}
