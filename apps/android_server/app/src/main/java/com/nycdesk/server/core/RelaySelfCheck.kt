package com.nycdesk.server.core

/**
 * 中继自检：从**本机**向一个地址发一次中继前导，把「有没有回应」变成界面上的事实。
 *
 * 为什么需要它（2026-12-07 现场）：用户切到移动网络后重连，报
 * `RELAY_UNAVAILABLE：连不上 2408:….自检要能分开两件事：
 *
 *   1. **本机 127.0.0.1:8443**：muxd 的首字节分流 + relay 进程活着 —— 这一条失败说明
 *      「服务端内部的中继腿」坏了（参数/端口/进程），与外部网络无关；
 *   2. **配置的对外入口**（如 `aisvr.asia:8443`）：整条外网路径（端口转发/NAT/DDNS）。
 *      注意有些路由器不支持 NAT 回环（hairpin），这一条从手机内部发起时**可能假失败** ——
 *      回环失败但外部正常是常见组合，所以结论里必须写清楚。
 *
 * 前导是一个假票：relay 会立刻回 `ERR bad_token`。**收到任何一行回应就说明腿是通的**，
 * 票据无效是预期的。
 */
sealed class RelayProbeResult {
    /** 收到回应（正常应该是一行 `ERR bad_token`）。 */
    data class Replied(val line: String) : RelayProbeResult()

    /** TCP 通了但没有回应（对端把连接关了或静默）。 */
    data class Silent(val detail: String) : RelayProbeResult()

    /** 连不上（拒绝/超时/没有路由）。 */
    data class Unreachable(val detail: String) : RelayProbeResult()

    /** 没配置目标，没测。 */
    data class Skipped(val reason: String) : RelayProbeResult()

    fun succeeded(): Boolean = this is Replied

    fun describe(): String = when (this) {
        is Replied -> "通了：$line"
        is Silent -> "连上了但没回应：$detail"
        is Unreachable -> "连不上：$detail"
        is Skipped -> "未测：$reason"
    }
}

/** 一次 TCP 交换的结果（抽成接口，单测不需要真网络）。 */
data class ExchangeResult(
    val connected: Boolean,
    val reply: String?,
    val error: String?,
)

interface RelayProbeSocket {
    fun exchange(host: String, port: Int, payload: ByteArray, timeoutMs: Int): ExchangeResult
}

/** 用 `java.net.Socket` 的真实现（Android 与桌面 JVM 通用）。 */
class TcpRelayProbeSocket : RelayProbeSocket {
    override fun exchange(host: String, port: Int, payload: ByteArray, timeoutMs: Int): ExchangeResult {
        var socket: java.net.Socket? = null
        return try {
            val target = java.net.InetSocketAddress(host, port)
            socket = java.net.Socket()
            socket.connect(target, timeoutMs)
            socket.soTimeout = timeoutMs
            socket.getOutputStream().apply {
                write(payload)
                flush()
            }
            val reader = socket.getInputStream().bufferedReader()
            val line = reader.readLine()
            if (line.isNullOrEmpty()) {
                ExchangeResult(connected = true, reply = null, error = null)
            } else {
                ExchangeResult(connected = true, reply = line, error = null)
            }
        } catch (error: Exception) {
            ExchangeResult(connected = false, reply = null, error = error.describe())
        } finally {
            runCatching { socket?.close() }
        }
    }

    private fun Exception.describe(): String {
        val message = message?.takeIf { it.isNotBlank() }
        return if (message != null) "${javaClass.simpleName}: $message" else javaClass.simpleName
    }
}

class RelaySelfCheck(
    private val socket: RelayProbeSocket = TcpRelayProbeSocket(),
    private val timeoutMs: Int = 3000,
) {
    fun probe(host: String, port: Int): RelayProbeResult {
        if (host.isBlank()) {
            return RelayProbeResult.Skipped("没有目标地址")
        }
        val payload = "$PREAMBLE${java.util.UUID.randomUUID()}\n".toByteArray(Charsets.US_ASCII)
        val exchange = socket.exchange(host, port, payload, timeoutMs)
        if (!exchange.connected) {
            return RelayProbeResult.Unreachable(exchange.error ?: "未知错误")
        }
        val reply = exchange.reply
        return if (reply.isNullOrBlank()) {
            RelayProbeResult.Silent("对端没有返回任何字节（入口可能连上了但没分给 relay）")
        } else {
            RelayProbeResult.Replied(reply.trim())
        }
    }

    companion object {
        /**
         * 中继前导的第一行（与 `server/signaling/internal/relay` 的协议一致）：
         * 首字节是 `N`（0x4E），muxd 据此把它分流给 relay，而不是信令。
         */
        const val PREAMBLE = "NYCDESK-RELAY/1 viewer selfcheck "
    }
}
