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
 * 被控端会话的 TLS 折层：**TLS 1.3 优先，同时接受 TLS 1.2**。
 *
 * 为什么放开 1.2（NYCD-441）：Win10 1809 主控的 Schannel 只有 TLS 1.2（桌面端 #217 已按
 * 同一口径修过），只开 1.3 会让那台主控连不上 Android 宿主。Android 10+ 的主控仍会协商到
 * 1.3；1.2 只作为对端能力上限的兜底，身份判据（SPKI pin / SRP-6a）两条路径完全相同。
 *
 * 证书由 [HostIdentity] 给出（Android 侧来自 Keystore，自签）。客户端用 SPKI pin 或
 * SRP-6a 认身份；服务端不校验证书链，也不需要客户端证书。
 */
object HostTls {

    /** 允许的协议集合：1.3 优先，1.2 兜底（老 Android 没有 1.3 时只剩 1.2）。 */
    val PROTOCOLS: Array<String> = arrayOf("TLSv1.3", "TLSv1.2")

    /**
     * 建一个只监听 [port] 的 `SSLServerSocket`。
     *
     * @param port 0 = 系统分配（测试用）；正式路径给用户端口。
     * @param bindAddr 默认回环/全网卡由 `null` 交给 JDK 决定（Android 上等同 0.0.0.0）。
     * @throws HostSessionException 端口被占用或本机 TLS 1.2/1.3 都不可用。
     */
    fun createServerSocket(identity: HostIdentity, port: Int, bindAddr: String? = null): SSLServerSocket {
        val keyManager = FixedKeyManager(identity)
        val context = SSLContext.getInstance("TLS").apply {
            init(arrayOf(keyManager), null, SecureRandom())
        }
        val socket = context.serverSocketFactory.createServerSocket() as SSLServerSocket
        val enabled = enabledProtocols(socket.supportedProtocols)
        if (enabled.isEmpty()) {
            runCatching { socket.close() }
            throw HostSessionException("本机不支持 ${PROTOCOLS.joinToString("/")}，拒绝建立会话")
        }
        socket.enabledProtocols = enabled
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
        val enabled = enabledProtocols(socket.supportedProtocols)
        if (enabled.isEmpty()) {
            throw HostSessionException("本机不支持 ${PROTOCOLS.joinToString("/")}，拒绝建立会话")
        }
        socket.enabledProtocols = enabled
        socket.soTimeout = timeoutMs
        socket.startHandshake()
    }

    /** 只开本机真的支持的协议（老 Android 没有 TLSv1.3 时自动只剩 1.2）。 */
    private fun enabledProtocols(supported: Array<String>): Array<String> =
        PROTOCOLS.filter { it in supported }.toTypedArray()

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
