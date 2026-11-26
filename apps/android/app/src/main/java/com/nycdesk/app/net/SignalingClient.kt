package com.nycdesk.app.net

import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.protocol.Reply
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.Closeable
import java.io.EOFException
import java.io.IOException
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.charset.StandardCharsets
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket

/**
 * 信令客户端：TCP + TLS 1.3 + SPKI pin → NDJSON 信封收发。
 *
 * 与服务端 internal/wire（TLS 1.3 / NDJSON）+ internal/app.Envelope 对齐；
 * 所有阻塞操作由调用方放到后台线程，本类不做线程调度。
 */
class SignalingClient(
    private val host: String,
    private val port: Int,
    /**
     * 信任的服务端身份（**签发中间 CA** 的 SPKI pin，1..4 条，支持轮换期并存）。
     *
     * 没有默认值：默认值只能是一个编译进来的开发 pin，而"生产忘了换"正是最贵的一类事故。
     * 取值路径见 [TrustResolver]（签名 manifest），调用方拿不到 pins 就不该走到这里。
     */
    private val pins: List<String>,
    private val timeoutMs: Int = 10_000,
) : Closeable {
    private var socket: SSLSocket? = null
    private var reader: BufferedReader? = null
    private var writer: BufferedWriter? = null

    /** 实际协商到的 TLS 版本（如 TLSv1.3），仅 startHandshake 成功后非空。 */
    var negotiatedProtocol: String? = null
        private set

    /** 实际校验通过的叶子 SPKI pin（与 server.pin 一致）。 */
    var verifiedPin: String? = null
        private set

    /** 建连 + TLS 握手 + 身份校验；任一步失败抛 IOException/CertificateException。 */
    fun connect() {
        val context = SSLContext.getInstance("TLS").apply {
            init(null, TlsPin.trustManagers(pins), null)
        }
        val raw = Socket()
        raw.connect(InetSocketAddress(host, port), timeoutMs)
        raw.soTimeout = timeoutMs
        val ssl = context.socketFactory.createSocket(raw, host, port, true) as SSLSocket
        try {
            // 服务端最低 TLS 1.3；显式优先 1.3，老设备不支持时沿用默认协商（由服务端拒绝低版本）。
            try {
                ssl.enabledProtocols = arrayOf("TLSv1.3", "TLSv1.2")
            } catch (_: IllegalArgumentException) {
                // 该设备协议列表不含 TLSv1.3 字面量，保留默认集合
            }
            ssl.startHandshake()
            negotiatedProtocol = ssl.session.protocol
            // 信令钉的是中间 CA，展示同一个对象（与 endpoint.json 里那条 pin 可以直接比对）
            verifiedPin = TlsPin.issuerPinOf(ssl.session.peerCertificates)
            socket = ssl
            reader = BufferedReader(InputStreamReader(ssl.inputStream, StandardCharsets.UTF_8))
            writer = BufferedWriter(OutputStreamWriter(ssl.outputStream, StandardCharsets.UTF_8))
        } catch (e: Exception) {
            try { ssl.close() } catch (_: Exception) { }
            throw e
        }
    }

    /** 真实 ping/ping_reply 往返；nonce 回显一致才算链路按协议打通。 */
    fun ping(): Reply.Ping {
        val nonce = System.currentTimeMillis() and 0x7FFF_FFFFL
        send(Msg.ping(nonce, System.currentTimeMillis()))
        return when (val reply = receiveReply()) {
            is Reply.Ping -> {
                if (reply.nonce != nonce) throw IOException("ping 回包 nonce 不一致：期望 $nonce，实际 ${reply.nonce}")
                reply
            }
            is Reply.Error -> throw IOException("信令 ping 被拒：${reply.code} ${reply.message}")
            else -> throw IOException("ping 收到意外消息 id=$reply")
        }
    }

    /** 凭配对码查被控端；成功后返回含 candidates 的应答（配对码一次性，用完即销毁）。 */
    fun lookup(code: String): Reply.Lookup {
        send(Msg.lookup(code, localAddress()))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Lookup -> return reply
                is Reply.Error -> throw IOException("配对失败 [${reply.code}] ${reply.message}")
                else -> Unit // 忽略心跳等非应答消息，继续找 lookup_reply
            }
        }
        throw IOException("未收到 lookup_reply")
    }

    /**
     * 注册本机设备身份。返回 `register_reply`；被拒（例如 schema 校验失败）抛带 code 的 IOException。
     *
     * 与 [lookup] 用同一套"忽略无关消息继续找应答"的循环：服务端会在同一连接上穿插心跳相关的
     * 消息，只读一条就断言是应答会在偶发时序下假失败。
     */
    fun register(deviceId: String, pubKeySpki: ByteArray?): Reply.Register {
        send(Msg.register(deviceId, pubKeySpki))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Register -> return reply
                is Reply.Error -> throw IOException("设备注册被拒 [${reply.code}] ${reply.message}")
                else -> Unit
            }
        }
        throw IOException("未收到 register_reply")
    }

    /**
     * 建会话并声明请求方公钥。
     *
     * 名字带 Session 是刻意的：本类另有一个无参 `connect()` 走 TCP+TLS，两者混用会在调用点
     * 看不出到底在建哪种连接，而"TLS 连上了"与"会话建上了"是完全不同的两件事。
     */
    fun connectSession(sessionId: String, deviceId: String, pubKeySpki: ByteArray?): Reply.Connect {
        send(Msg.connect(sessionId, deviceId, pubKeySpki))
        repeat(8) {
            when (val reply = receiveReply()) {
                is Reply.Connect -> return reply
                is Reply.Error -> throw IOException("建会话被拒 [${reply.code}] ${reply.message}")
                else -> Unit
            }
        }
        throw IOException("未收到 connect_reply")
    }

    private fun send(line: String) {
        val w = writer ?: throw IOException("信令未连接")
        w.write(line)
        w.newLine()
        w.flush()
    }

    private fun receiveReply(): Reply {
        val r = reader ?: throw IOException("信令未连接")
        while (true) {
            val line = r.readLine() ?: throw EOFException("信令连接被服务端关闭")
            if (line.isNotBlank()) return Reply.parse(line)
        }
    }

    private fun localAddress(): String =
        socket?.localSocketAddress?.toString()?.substringBefore(':') ?: ""

    override fun close() {
        try { socket?.close() } catch (_: Exception) { }
        socket = null
        reader = null
        writer = null
    }
}
