package com.nycdesk.app.net.host

import java.net.InetSocketAddress
import java.security.Principal
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.cert.X509Certificate
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509ExtendedKeyManager

/**
 * 被控端会话的 TLS 折层：**只接受 TLS 1.3**。
 *
 * 与主控端（`SessionClient` 把 `enabledProtocols` 钉成 TLSv1.3）对称。被控端不提供
 * "降级到 1.2"的开关：一旦允许 1.2，协商降级就会变成一个没人处理的中间态，而这条通道
 * 承载的是键盘、画面和未来的远程解锁口令。
 *
 * 证书由 [HostIdentity] 给出（Android 侧来自 Keystore，自签）。客户端用 SPKI pin 或
 * SRP-6a 认身份；服务端不校验证书链，也不需要客户端证书。
 */
object HostTls {

    const val PROTOCOL = "TLSv1.3"

    /**
     * 建一个只监听 [port] 的 `SSLServerSocket`。
     *
     * @param port 0 = 系统分配（测试用）；正式路径给用户端口。
     * @param bindAddr 默认回环/全网卡由 `null` 交给 JDK 决定（Android 上等同 0.0.0.0）。
     * @throws HostSessionException 端口被占用或本机不支持 TLS 1.3（后者不许降级）。
     */
    fun createServerSocket(identity: HostIdentity, port: Int, bindAddr: String? = null): SSLServerSocket {
        val keyManager = FixedKeyManager(identity)
        val context = SSLContext.getInstance("TLS").apply {
            init(arrayOf(keyManager), null, SecureRandom())
        }
        val socket = context.serverSocketFactory.createServerSocket() as SSLServerSocket
        if (PROTOCOL !in socket.supportedProtocols) {
            runCatching { socket.close() }
            throw HostSessionException(
                "本机不支持 $PROTOCOL（Android 10 起才提供）；被控端不会以低版本 TLS 运行",
            )
        }
        socket.enabledProtocols = arrayOf(PROTOCOL)
        try {
            socket.reuseAddress = true
            // backlog 1 时并发连接会在内核队列里被丢：accept 线程已不阻塞在握手/会话上（F-09），
            // 留 8 个排队位吸收重连与慢握手期间的突发。
            socket.bind(InetSocketAddress(bindAddr ?: "0.0.0.0", port), 8)
        } catch (e: Exception) {
            runCatching { socket.close() }
            throw HostSessionException(bindFailureMessage(port, e), e)
        }
        return socket
    }

    /** 握手在同一线程上跑；失败按"这条连接不算会话"处理，不影响监听端口。 */
    fun handshake(socket: SSLSocket, timeoutMs: Int) {
        if (PROTOCOL !in socket.supportedProtocols) {
            throw HostSessionException("本机不支持 $PROTOCOL，拒绝建立会话")
        }
        socket.enabledProtocols = arrayOf(PROTOCOL)
        socket.soTimeout = timeoutMs
        socket.startHandshake()
    }

    private fun bindFailureMessage(port: Int, error: Exception): String {
        val message = error.message.orEmpty()
        return if (error is java.net.BindException || message.contains("in use", ignoreCase = true)) {
            "端口 $port 已被占用：换一个端口再试（同一台手机同一时刻只能服务一条被控会话）"
        } else {
            "监听端口 $port 失败：${error.javaClass.simpleName} ${message}".trim()
        }
    }

    /**
     * 一把证书 + 一把私钥的固定 KeyManager。
     *
     * 为什么不用 `KeyManagerFactory`：Android Keystore 的私钥不能导出，而
     * `KeyManagerFactory.init(keystore, ...)` 在部分版本上要求能取出密钥材料。直接实现
     * `X509ExtendedKeyManager` 只暴露引用，私钥始终留在 Keystore 里。
     */
    private class FixedKeyManager(private val identity: HostIdentity) : X509ExtendedKeyManager() {

        private val aliases = arrayOf(ALIAS)

        override fun getServerAliases(keyType: String?, issuers: Array<out Principal>?): Array<String> = aliases

        override fun chooseServerAlias(
            keyType: String?,
            issuers: Array<out Principal>?,
            socket: java.net.Socket?,
        ): String = ALIAS

        override fun getCertificateChain(alias: String?): Array<X509Certificate>? =
            if (alias == ALIAS) arrayOf(identity.certificate) else null

        override fun getPrivateKey(alias: String?): PrivateKey? =
            if (alias == ALIAS) identity.privateKey else null

        override fun getClientAliases(keyType: String?, issuers: Array<out Principal>?): Array<String> = emptyArray()

        override fun chooseClientAlias(
            keyType: Array<out String>?,
            issuers: Array<out Principal>?,
            socket: java.net.Socket?,
        ): String? = null

        private companion object {
            const val ALIAS = "nycdesk-host"
        }
    }

}
