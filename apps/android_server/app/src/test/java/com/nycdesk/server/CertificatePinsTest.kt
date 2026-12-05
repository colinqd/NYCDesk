package com.nycdesk.server

import com.nycdesk.server.core.CertificatePins
import org.junit.Assert.*
import org.junit.Test

/**
 * 指纹算得对不对，靠**生产者给的夹具**证明。
 *
 * 夹具是 `go run ./cmd/devcert` 的输出（同一份 devcert 代码，与客户端 `TlsPin` 口径一致）：
 *
 * ```
 * server/signaling> go run ./cmd/devcert -out <dir> -hosts 127.0.0.1,localhost,192.168.1.10
 * pin=<devcert-ca.pin 的内容>   leaf_pin=<devcert-leaf.pin 的内容>
 * ```
 *
 * 没有这份夹具，Kotlin 这边自己算自己比永远绿 —— 而「客户端填了这串却报 TLS_PIN_MISMATCH」
 * 正是最容易在真机上才发现的错。
 */
class CertificatePinsTest {

    private fun resource(name: String): String =
        javaClass.getResourceAsStream("/$name")!!.use { it.readBytes().toString(Charsets.US_ASCII) }

    @Test
    fun `CA 的 SPKI 指纹与 Go 侧 devcert 算出来的一致`() {
        val expected = resource("devcert-ca.pin").trim()
        assertEquals(expected, CertificatePins.pinOfPem(resource("devcert-ca.pem")))
    }

    @Test
    fun `服务端下发的链首是叶子，不是显示给用户的那张 CA`() {
        // 客户端取签发者（链上第二张）；界面显示的是 ca.pem。两者必须能区分开，
        // 不然「把叶子 pin 显示给用户」这种错在单测里看不出来。
        val leafPin = resource("devcert-leaf.pin").trim()
        val caPin = resource("devcert-ca.pin").trim()
        assertEquals(leafPin, CertificatePins.pinOfPem(resource("devcert-server-chain.pem")))
        assertTrue("夹具本身要能区分叶子与 CA", leafPin != caPin)
    }

    @Test
    fun `指纹格式是 64 位小写 hex`() {
        val pin = CertificatePins.pinOfPem(resource("devcert-ca.pem"))!!
        assertEquals(64, pin.length)
        assertTrue(pin, pin.all { it.isDigit() || it in 'a'..'f' })
        assertEquals(pin, pin.lowercase())
    }

    @Test
    fun `规范化接受大写、拒绝长度不对或非十六进制`() {
        val pin = "D682F55B98A7D174C506182DB982B398A8492DA3B0372C46DA2B1C228A50AC29"
        assertEquals(pin.lowercase(), CertificatePins.normalizePin(pin))
        assertNull(CertificatePins.normalizePin(pin.dropLast(1)))
        assertNull(CertificatePins.normalizePin("zz" + pin.drop(2)))
        assertNull(CertificatePins.normalizePin(""))
    }

    @Test
    fun `解析不了的 PEM 返回 null 而不是抛异常`() {
        assertNull(CertificatePins.pinOfPem("not a pem"))
        assertNotNull(CertificatePins.pinOfPem(resource("devcert-ca.pem")))
    }
}
