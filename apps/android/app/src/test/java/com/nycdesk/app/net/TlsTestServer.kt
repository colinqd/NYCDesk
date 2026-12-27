package com.nycdesk.app.net

import java.io.ByteArrayInputStream
import java.io.File
import java.io.Closeable
import java.net.InetAddress
import java.security.KeyFactory
import java.security.KeyStore
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.security.spec.PKCS8EncodedKeySpec
import java.util.Base64
import java.util.concurrent.atomic.AtomicInteger
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket

/**
 * 单测用的**真** TLS 服务端（只绑 127.0.0.1、端口由系统分配）。
 *
 * 为什么不用假 TrustManager 直接调一遍 `checkServerTrusted`：这次要证明的是「一次真实握手
 * 在 TOFU 下的三种结局」——首次接受、一致、身份变了。假调用能证明判定函数，证明不了
 * JSSE 把我们的异常包成 `SSLHandshakeException` 之后、调用方还能不能按类型认出来。
 * 那条链路正是安全错误被洗成「连不上」的地方（NYCD-34）。
 *
 * 证书夹具在 `src/test/resources/tls/`：两张由同一 CA 签的叶子（证明钉的是 CA，不是叶子）
 * 与一张自签叶子（证明自建服务器那一条路）。全部是一次性生成的测试数据，与部署无关。
 */
internal class TlsTestServer(
    certResource: String,
    keyResource: String,
    chainResources: List<String> = emptyList(),
    /** 握手完成后在同一条流上做什么（null = 什么都不做，只等客户端关连接）。 */
    private val afterHandshake: ((SSLSocket) -> Unit)? = null,
    /**
     * 第一次 accept 之前先睡多久。现场形状是「7812 已经 listen、宿主还没回到 accept 循环」：
     * 这时客户端的 TCP 是通的（进内核 backlog），TLS 却要等到 accept 才有人应答。
     */
    private val acceptDelayMs: Long = 0,
    /**
     * 服务端允许的协议（null = JVM 默认，含 1.3 与 1.2）。
     * 模拟只支持 TLS 1.2 的 Win10 1809 宿主时传 `arrayOf("TLSv1.2")`。
     */
    protocols: Array<String>? = null,
) : Closeable {

    private val server: SSLServerSocket
    private val accepted = ArrayList<SSLSocket>()
    private val thread: Thread

    /** 已 accept 的连接数（含握手失败的）：用来断言「1.3 失败后只重试了一次 1.2」。 */
    val acceptedConnections = AtomicInteger(0)

    /** 握手成功的连接数。 */
    val completedHandshakes = AtomicInteger(0)

    init {
        val leaf = certificate(certResource)
        val chain = arrayOf(leaf) + chainResources.map { certificate(it) }
        val store = KeyStore.getInstance("PKCS12").apply {
            load(null, null)
            setKeyEntry("server", privateKey(keyResource), PASSWORD, chain)
        }
        val kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm()).apply {
            init(store, PASSWORD)
        }
        val context = SSLContext.getInstance("TLS").apply { init(kmf.keyManagers, null, null) }
        server = context.serverSocketFactory
            .createServerSocket(0, 16, InetAddress.getByName("127.0.0.1")) as SSLServerSocket
        if (protocols != null) {
            server.enabledProtocols = protocols
        }
        thread = Thread({ acceptLoop() }, "tls-test-server").apply {
            isDaemon = true
            start()
        }
    }

    /** 这台服务端的端口（每次运行都由系统分配，测试之间不会撞端口）。 */
    val port: Int get() = server.localPort

    private fun acceptLoop() {
        if (acceptDelayMs > 0) {
            runCatching { Thread.sleep(acceptDelayMs) }
        }
        while (true) {
            val socket = try {
                server.accept() as SSLSocket
            } catch (_: Exception) {
                return
            }
            acceptedConnections.incrementAndGet()
            try {
                socket.startHandshake()
                completedHandshakes.incrementAndGet()
                afterHandshake?.invoke(socket)
            } catch (_: Exception) {
                // 客户端拒绝握手的用例走的就是这条：服务端自己不需要断言什么。
            }
            synchronized(accepted) { accepted.add(socket) }
        }
    }

    override fun close() {
        try { server.close() } catch (_: Exception) { }
        synchronized(accepted) {
            accepted.forEach { runCatching { it.close() } }
            accepted.clear()
        }
        thread.join(2_000)
    }

    companion object {
        /** PKCS#12 的口令：同一个常量给"打包"与"宿主参数"两处用。 */
        const val PKCS12_PASSWORD = "nycd-test"

        private val PASSWORD = PKCS12_PASSWORD.toCharArray()

        /** 按会话帧格式（`[u32 LE 长度][payload]`）写一条控制消息。 */
        fun writeFrame(socket: SSLSocket, text: String) {
            val payload = text.toByteArray(Charsets.UTF_8)
            val frame = Framing.appendFrame(payload)
            socket.outputStream.write(frame)
            socket.outputStream.flush()
        }

        /**
         * 把 `/tls/` 里的一对证书/私钥打成 PKCS#12，写到 [dir] 并返回文件。
         *
         * 给跨进程用例用：宿主 `--tls-cert-pfx` 只认 PKCS#12。用同一份夹具而不是另生成一张，
         * 是为了让"进程内的 TlsTestServer"与"真的宿主"出示**同一张**证书——否则两边各有一份
         * 身份，跨进程那条证据就不知道在证哪一边。
         */
        fun pkcs12File(certResource: String, keyResource: String, dir: File): File {
            val store = KeyStore.getInstance("PKCS12").apply {
                load(null, null)
                setKeyEntry("server", privateKey(keyResource), PASSWORD, arrayOf(certificate(certResource)))
            }
            val file = File(dir, "host-session.p12")
            file.outputStream().use { store.store(it, PKCS12_PASSWORD.toCharArray()) }
            return file
        }

        fun certificate(resource: String): X509Certificate =
            CertificateFactory.getInstance("X.509")
                .generateCertificate(ByteArrayInputStream(pem(resource))) as X509Certificate

        private fun privateKey(resource: String) = KeyFactory.getInstance("EC")
            .generatePrivate(PKCS8EncodedKeySpec(pem(resource)))

        /** 读 `/tls/<name>` 并去掉 PEM 头尾；用 JDK 的 Base64（Android 桩在 JVM 单测里返回 null）。 */
        private fun pem(resource: String): ByteArray {
            val text = TlsTestServer::class.java.getResourceAsStream("/tls/$resource")
                ?.bufferedReader()?.use { it.readText() }
                ?: error("缺少测试夹具 /tls/$resource")
            val body = text.lineSequence()
                .filter { !it.startsWith("-----") }
                .joinToString("")
            return Base64.getMimeDecoder().decode(body)
        }
    }
}
