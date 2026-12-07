package com.nycdesk.server

import com.nycdesk.server.core.UpdateReasons
import com.nycdesk.server.core.UpdateTlsPin
import com.nycdesk.server.core.UpdateTlsPinException
import java.io.ByteArrayInputStream
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * 更新下载的 TLS 身份判定（NYCD-162 第三轮缺陷 2 的 Android 半边）。
 *
 * 缺陷长什么样：更新清单与 APK 都走 https，如果下载路径信任系统根，中间人只需要一张
 * 公网 CA 签的证书就能递一份"自签的清单 + 自己签的 APK"，后两道校验（sha256、发布签名）
 * 都会毫无怨言地通过。所以这里必须证明：**链上签发 CA 的指纹不在钉表里就拒绝**，
 * 而且拒绝的原因不能被洗成"连不上"。
 *
 * 夹具沿用 `go run ./cmd/devcert` 的产物：与客户端 `TlsPin`、Go 侧 `secure.FingerprintSPKI`
 * 同一份数据。自己造一套证书来测自己的实现，等于用同一个假设证明自己。
 */
class UpdateTlsPinTest {

    private fun resource(name: String): String =
        javaClass.getResourceAsStream("/$name")!!.use { it.readBytes().toString(Charsets.US_ASCII) }

    private fun chainOf(pem: String): List<X509Certificate> {
        val factory = CertificateFactory.getInstance("X.509")
        return factory.generateCertificates(ByteArrayInputStream(pem.toByteArray(Charsets.US_ASCII)))
            .map { it as X509Certificate }
    }

    // 1 条、2 条的区别是"服务端有没有随链发 CA"，判定必须分得清。
    private val chain by lazy { chainOf(resource("devcert-server-chain.pem")) }
    private val caPin by lazy { resource("devcert-ca.pin").trim() }
    private val leafPin by lazy { resource("devcert-leaf.pin").trim() }

    private fun rejection(block: () -> Unit): UpdateTlsPinException {
        try {
            block()
        } catch (error: UpdateTlsPinException) {
            return error
        }
        fail("应当拒绝，实际通过了")
        throw AssertionError("unreachable")
    }

    @Test
    fun `钉表里的 CA 能认出来`() {
        assertTrue("夹具本身要有叶子+CA 两张", chain.size >= 2)
        UpdateTlsPin.require(chain, listOf(caPin))
    }

    @Test
    fun `CA 不在钉表里时拒绝`() {
        // 换一条形状合法的 pin：这正是"连到了别的服务器（或有人在中间）"的样子。
        val other = "0".repeat(64)
        assertEquals(UpdateTlsPin.PIN_MISMATCH, rejection { UpdateTlsPin.require(chain, listOf(other)) }.reason)
    }

    @Test
    fun `钉叶子不认 CA 的口径下拒绝`() {
        // 钉的是签发 CA（D-053）。把叶子 pin 填进钉表必须失败 —— 否则"一半客户端钉叶子、
        // 一半钉 CA"的混用会悄悄成立，而叶子每 90 天换一次私钥。
        assertEquals(UpdateTlsPin.PIN_MISMATCH, rejection { UpdateTlsPin.require(chain, listOf(leafPin)) }.reason)
    }

    @Test
    fun `服务端只发叶子时报链不完整而不是 pin 不匹配`() {
        // 两种错的处置完全不同：链不完整是部署漏发，pin 不匹配是身份变了。
        val error = rejection { UpdateTlsPin.require(chain.take(1), listOf(caPin)) }
        assertEquals(UpdateTlsPin.CHAIN_INCOMPLETE, error.reason)
        assertEquals(UpdateReasons.TLS_CHAIN_INCOMPLETE, error.reason)
    }

    @Test
    fun `钉表为空等于通道关闭`() {
        assertEquals(UpdateTlsPin.PIN_MISSING, rejection { UpdateTlsPin.require(chain, emptyList()) }.reason)
        // 全是非法内容的钉表同样不能变成"跳过校验"。
        assertEquals(UpdateTlsPin.PIN_MISSING, rejection { UpdateTlsPin.require(chain, listOf("not-a-pin")) }.reason)
    }

    @Test
    fun `钉表解析接受注释与空行并规范化大小写`() {
        val text = """
            # 发布方的 CA（与 pki/manifest.json 的 pins 相同）

            ${caPin.uppercase()}
        """.trimIndent()
        assertEquals(listOf(caPin), UpdateTlsPin.parse(text))
        assertEquals(emptyList<String>(), UpdateTlsPin.parse("# 只有注释\n\n"))
    }

    @Test
    fun `钉表里的非法行报错而不是被跳过`() {
        try {
            UpdateTlsPin.parse("$caPin\nzzzz")
            fail("非法行必须报错")
        } catch (error: IllegalArgumentException) {
            assertTrue("错误信息要指出行号：${error.message}", error.message!!.contains("2"))
        }
    }

    @Test
    fun `随包 assets 的钉表就是 pki manifest 里那条`() {
        // 这条断言盯的是"发布时忘了换"：assets/update-pins.txt 与 pki/manifest.json 是
        // 同一个私有 PKI 的信任锚，两边不一致时更新会以 PIN_MISMATCH 全量失败。
        // 夹具取自仓库里的 pki/manifest.json（它就是客户端内置的那份），不在这边抄一个值。
        val manifest = java.io.File("../../../pki/manifest.json")
        assertTrue("找不到 pki/manifest.json（工作目录 ${java.io.File(".").absolutePath}）", manifest.isFile)
        // 单测里 org.json 是 Android stub（调用即抛 not mocked），所以按文本抓 pins。
        val expected = Regex("\"pins\"\\s*:\\s*\\[([^]]*)]")
            .find(manifest.readText())
            ?.groupValues?.get(1)
            ?.let { body -> Regex("[0-9a-fA-F]{64}").findAll(body).map { it.value.lowercase() }.toList() }
            ?: emptyList()
        val asset = java.io.File("src/main/assets/update-pins.txt")
        assertTrue("找不到随包的钉表", asset.isFile)
        assertEquals(expected, UpdateTlsPin.parse(asset.readText()))
    }
}
