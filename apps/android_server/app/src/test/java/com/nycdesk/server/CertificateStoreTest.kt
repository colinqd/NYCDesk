package com.nycdesk.server

import com.nycdesk.server.core.CertificateStore
import com.nycdesk.server.core.ServerPaths
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class CertificateStoreTest {

    @get:Rule
    val temp = TemporaryFolder()

    private lateinit var paths: ServerPaths
    private var generateCalls = 0
    private var generateResult: String? = null

    private fun resource(name: String): String =
        javaClass.getResourceAsStream("/$name")!!.use { it.readBytes().toString(Charsets.US_ASCII) }

    private fun storeWithRealGenerator(): CertificateStore {
        paths = ServerPaths(temp.newFolder("files"))
        return CertificateStore(paths) {
            generateCalls++
            val failure = generateResult
            if (failure == null) {
                paths.tlsDir.mkdirs()
                // 内容就是 Go devcert 的产物：证书复用这条判据才能在「真的能解析」的输入上成立。
                paths.caPem.writeText(resource("devcert-ca.pem"))
                paths.chainPem.writeText(resource("devcert-server-chain.pem"))
                paths.keyPem.writeText("test-key-placeholder")
                paths.pinFile.writeText(resource("devcert-ca.pin"))
            }
            failure
        }
    }

    @Test
    fun `首次启动生成证书并落盘`() {
        val store = storeWithRealGenerator()
        val result = store.ensure(listOf("127.0.0.1"))
        assertTrue(result is CertificateStore.Result.Ok)
        result as CertificateStore.Result.Ok
        assertEquals(1, generateCalls)
        assertTrue(result.generated)
        assertEquals(resource("devcert-ca.pin").trim(), result.pin)
        assertTrue(paths.caPem.isFile)
        assertTrue(paths.chainPem.isFile)
    }

    @Test
    fun `再次启动复用同一张证书、同一指纹`() {
        val store = storeWithRealGenerator()
        val first = store.ensure(listOf("127.0.0.1")) as CertificateStore.Result.Ok
        val second = store.ensure(listOf("127.0.0.1")) as CertificateStore.Result.Ok
        assertEquals("第二次启动不许重新生成证书（会换掉客户端钉的身份）", 1, generateCalls)
        assertFalse(second.generated)
        assertEquals(first.pin, second.pin)
    }

    @Test
    fun `pin 文件丢了就按 ca 重算，绝不重新生成证书`() {
        val store = storeWithRealGenerator()
        store.ensure(listOf("127.0.0.1"))
        paths.pinFile.delete()

        val again = store.ensure(listOf("127.0.0.1")) as CertificateStore.Result.Ok
        assertEquals(1, generateCalls)
        assertEquals(resource("devcert-ca.pin").trim(), again.pin)
        assertNotNull("要让用户知道这串是怎么来的", again.note)
        assertTrue(paths.pinFile.isFile)
    }

    @Test
    fun `pin 文件内容坏了也只重算不换证书`() {
        val store = storeWithRealGenerator()
        store.ensure(listOf("127.0.0.1"))
        paths.pinFile.writeText("deadbeef\n")

        val again = store.ensure(listOf("127.0.0.1")) as CertificateStore.Result.Ok
        assertEquals(1, generateCalls)
        assertEquals(resource("devcert-ca.pin").trim(), again.pin)
    }

    @Test
    fun `证书文件缺失才算需要重新生成`() {
        val store = storeWithRealGenerator()
        store.ensure(listOf("127.0.0.1"))
        paths.caPem.delete()

        val again = store.ensure(listOf("127.0.0.1")) as CertificateStore.Result.Ok
        assertEquals(2, generateCalls)
        assertTrue("换证书是用户必须知道的事", again.generated)
    }

    @Test
    fun `生成失败要给出原因而不是空指纹`() {
        val store = storeWithRealGenerator()
        generateResult = "certgen 退出码 2（-out 不可写）"
        val result = store.ensure(listOf("127.0.0.1"))
        assertTrue(result is CertificateStore.Result.Error)
        assertTrue((result as CertificateStore.Result.Error).message.contains("退出码 2"))
    }

    @Test
    fun `ca 损坏且没有 pin 时报错，不静默换身份`() {
        paths = ServerPaths(temp.newFolder("broken"))
        paths.tlsDir.mkdirs()
        paths.caPem.writeText("garbage")
        paths.chainPem.writeText(resource("devcert-server-chain.pem"))
                paths.keyPem.writeText("test-key-placeholder")
        val store = CertificateStore(paths) { error("证书齐全时不该再生成") }
        val result = store.ensure(listOf("127.0.0.1"))
        assertTrue(result is CertificateStore.Result.Error)
    }

    @Test
    fun `身份三件与派生的 pin 文件区分开`() {
        paths = ServerPaths(File(temp.root, "x"))
        assertEquals(3, paths.identityFiles().size)
        assertFalse("pin 是派生物，不该算进「身份齐全」", paths.identityFiles().contains(paths.pinFile))
        assertEquals(File(paths.tlsDir, "server.pin"), paths.pinFile)
    }
}
