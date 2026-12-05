package com.nycdesk.server.core

import java.io.IOException
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket

/**
 * 「这个端口现在能不能绑」的一次探测。
 *
 * 为什么要先探再起：Go 进程绑不上时只会在 stderr 打一行然后退出，用户在手机上看到的
 * 是「启动失败」四个字；而真正要做的动作是「换端口」或「关掉占着它的 App」。先在 App 侧
 * 探一次，就能把这句动作直接说出来，并且**在起任何进程之前**失败（不会留下半个服务的残局）。
 */
interface PortProbe {
    /** 返回 null 表示可绑；否则返回失败原因（可照做的那句话由 [PortChecks] 拼）。 */
    fun tcp(host: String, port: Int): String?

    fun udp(host: String, port: Int): String?
}

object SystemPortProbe : PortProbe {
    override fun tcp(host: String, port: Int): String? = try {
        ServerSocket().use { socket ->
            socket.reuseAddress = false
            socket.bind(InetSocketAddress(InetAddress.getByName(host), port))
        }
        null
    } catch (error: IOException) {
        reason(error)
    } catch (error: SecurityException) {
        reason(error)
    }

    // UDP 必须显式关掉 SO_REUSEADDR：Java 的 DatagramSocket 默认打开它，于是「端口被 Go 占着」
    // 也能绑成功，探测会假绿 —— 那种绿比没有探测更贵。
    override fun udp(host: String, port: Int): String? = try {
        DatagramSocket(null).use { socket ->
            socket.reuseAddress = false
            socket.bind(InetSocketAddress(InetAddress.getByName(host), port))
        }
        null
    } catch (error: IOException) {
        reason(error)
    } catch (error: SecurityException) {
        reason(error)
    }

    private fun reason(error: Exception): String =
        error.message?.takeIf { it.isNotBlank() } ?: error.javaClass.simpleName
}

/** 一条「起不来」的原因：端口 + 协议 + 系统原话。 */
data class PortConflict(val port: Int, val protocol: String, val detail: String) {
    fun message(): String =
        "端口 $port/$protocol 已被占用（$detail）。请换一个端口，或先停掉占着它的应用再启动。"
}

object PortChecks {
    /** 通配地址：入口与 STUN 要对整个网络可达。 */
    fun wildcardHost(ipv6: Boolean): String = if (ipv6) "::" else "0.0.0.0"

    /** 会导致启动失败的那些。顺序即启动顺序。 */
    fun blocking(probe: PortProbe, ports: ServerPorts, ipv6: Boolean): List<PortConflict> {
        val wildcard = wildcardHost(ipv6)
        val conflicts = mutableListOf<PortConflict>()
        fun tcp(host: String, port: Int) {
            probe.tcp(host, port)?.let { conflicts += PortConflict(port, "tcp", "$host:$port $it") }
        }
        fun udp(host: String, port: Int) {
            probe.udp(host, port)?.let { conflicts += PortConflict(port, "udp", "$host:$port $it") }
        }
        tcp("127.0.0.1", ports.signaling)
        tcp("127.0.0.1", ports.relay)
        tcp(wildcard, ports.entry)
        udp(wildcard, ports.stun)
        return conflicts
    }

    /**
     * 不阻断启动、但必须如实显示的那些。
     *
     * STUN 的备用端口（主端口 +1）是**尽力**绑的：`internal/stun` 绑不上就只跑主端口，
     * 客户端把 NAT 映射行为报成 Unknown（打洞仍然能试，只是少了「对称 NAT」这个判据）。
     * 这里如实说出来，而不是让它悄悄降级。
     */
    fun warnings(probe: PortProbe, ports: ServerPorts, ipv6: Boolean): List<String> {
        val wildcard = wildcardHost(ipv6)
        val detail = probe.udp(wildcard, ports.stunAlternate)
        return if (detail == null) {
            emptyList()
        } else {
            listOf(
                "STUN 备用端口 ${ports.stunAlternate}/udp 不可用（$wildcard:${ports.stunAlternate} $detail）：" +
                    "STUN 只跑主端口 ${ports.stun}，客户端会把 NAT 映射行为报成 Unknown（打洞仍可尝试）。",
            )
        }
    }
}
