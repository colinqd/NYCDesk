package com.nycdesk.server.core

import java.io.File

/**
 * 四个 Go 二进制在 `nativeLibraryDir` 里的名字。
 *
 * 为什么必须是 `lib<n>.so`：Android 只允许从这个目录 exec。APK 里的其他位置（assets、
 * data 目录）从 Android 10 起一律拒绝执行 ELF（W^X），把二进制改名成「看着像库」的文件
 * 是唯一被系统认可的做法；`packaging.jniLibs.useLegacyPackaging = true` 保证它们在安装时
 * 被解压到这个目录（否则 .so 留在 APK 里，目录是空的，exec 直接 ENOENT）。
 */
class NativeBinaries(val dir: File) {
    val muxd: String = file("libnycdesk-muxd.so")
    val signaling: String = file("libnycdesk-signaling.so")
    val relay: String = file("libnycdesk-relay.so")
    val cert: String = file("libnycdesk-cert.so")

    fun file(name: String): String = File(dir, name).absolutePath
}

/**
 * 应用私有目录里的落盘位置。
 *
 * 全部放在 `filesDir` 下而不是 `cacheDir`：证书、密钥与设备信任记录是**身份**，被系统
 * 清理掉就意味着服务器换了一张证书、所有客户端的 pin 全部失效。
 */
class ServerPaths(val filesDir: File) {
    val tlsDir: File = File(filesDir, "tls")
    val caPem: File = File(tlsDir, "ca.pem")
    val chainPem: File = File(tlsDir, "server.pem")
    val keyPem: File = File(tlsDir, "server.key")
    val pinFile: File = File(tlsDir, "server.pin")
    val identityStore: File = File(filesDir, "identity/device_identities.json")
    val relaySecret: File = File(filesDir, "relay.secret")

    /** 进程的工作目录：拿 filesDir 当 cwd，避免 Go 把任何相对路径写进只读的 / 。 */
    val workDir: File = filesDir

    /**
     * 真正属于「身份」的三件：缺任何一件都必须重新生成整套证书。
     *
     * `server.pin` 不在其中，因为它是**派生数据**（= ca.pem 的 SPKI 指纹）：丢了按 ca.pem
     * 重算即可。把它算进「齐全」会让「pin 文件不见了」变成「换一张证书」，
     * 而换证书意味着所有客户端都要重新填指纹 —— 代价与「重算一行」完全不对称。
     */
    fun identityFiles(): List<File> = listOf(caPem, chainPem, keyPem)
}

/**
 * 一次启动用到的命令行。顺序即启动顺序（证书先于信令，入口最后）。
 *
 * [relay] 为 null 表示**中继未启用**：没有配置对外入口时它是关的（2026-12-07 现场之后）。
 * 关着的时候入口也不带 `-relay`，这样「中继前导」会在入口处被明确拒掉并留一行原因，
 * 而不是拨到一个根本不存在的后端。
 */
data class LaunchPlan(
    val certificate: List<String>,
    val signaling: List<String>,
    val relay: List<String>?,
    val muxd: List<String>,
    val advertisedHost: String? = null,
    val advertisedPort: Int? = null,
) {
    val relayEnabled: Boolean get() = relay != null
    val all: List<List<String>> get() = listOfNotNull(signaling, relay, muxd)
}

object LaunchPlans {
    /**
     * 中继票据密钥的环境变量名。与 `server/signaling` 的 `--relay-secret-env` 默认值同一个，
     * 两端必须指向**同一把**密钥，否则客户端拿到票后中继回 `bad_token`。
     */
    const val RELAY_SECRET_ENV = "NYCDESK_RELAY_SECRET"

    /** 首次启动（或证书缺失时）生成证书链：`cmd/devcert`（仓库里既有的自签证书工具）。 */
    fun certificate(bin: NativeBinaries, paths: ServerPaths, hosts: List<String>): List<String> =
        listOf(
            bin.cert,
            "-out", paths.tlsDir.absolutePath,
            "-hosts", hosts.joinToString(","),
        )

    /**
     * 组装三条常驻进程的命令行。
     *
     * 两个地址的区分（`docs/ingress.md` §3.5，线上踩过一次）：
     * - **绑定地址**：信令 `-listen 127.0.0.1:9443`、中继 `-listen 127.0.0.1:9444`，只回环；
     * - **下发地址**：信令 `-relay-addr/--relay-port` 是**发给会话两端去拨的**地址，必须等于
     *   入口（手机对外地址 + 入口端口），写成中继自己的回环地址会让客户端拨自己的 127.0.0.1。
     *
     * @param advertisedHost 用户配置的**对外入口**（域名/公网 IPv4）。null = 不启用中继：
     *   「本机地址」不能当广告地址（2026-12-07：手机自己的 IPv6 被下发，客户端 NoRouteToHost）。
     * @param ipv6 入口与 STUN 是否用 IPv6 通配地址。双栈 listen 同时接受 IPv4，
     *   而手机拿到运营商公网 IPv6 时这是**唯一**能被外网主动连进来的形态（蜂窝是 CGNAT）。
     */
    fun plan(
        bin: NativeBinaries,
        paths: ServerPaths,
        ports: ServerPorts,
        advertisedHost: String?,
        advertisedPort: Int? = null,
        ipv6: Boolean,
    ): LaunchPlan {
        val host = advertisedHost?.trim()?.takeIf { it.isNotEmpty() }
        val relayPort = advertisedPort ?: ports.entry
        val signaling = buildList {
            addAll(
                listOf(
                    bin.signaling,
                    "-listen", "127.0.0.1:${ports.signaling}",
                    "-require-tls",
                    "-tls-cert", paths.chainPem.absolutePath,
                    "-tls-key", paths.keyPem.absolutePath,
                    "-identity-store", paths.identityStore.absolutePath,
                ),
            )
            if (host != null) {
                addAll(listOf("-relay-addr", host, "-relay-port", relayPort.toString()))
            }
            addAll(
                listOf(
                    "-relay-secret-env", RELAY_SECRET_ENV,
                    "-stun-addr", wildcard(ports.stun, ipv6),
                    "-log-level", "info",
                ),
            )
        }
        val relay = if (host == null) {
            null
        } else {
            listOf(
                bin.relay,
                "-listen", "127.0.0.1:${ports.relay}",
                "-secret-file", paths.relaySecret.absolutePath,
            )
        }
        val muxd = buildList {
            addAll(
                listOf(
                    bin.muxd,
                    "-listen", wildcard(ports.entry, ipv6),
                    "-signaling", "127.0.0.1:${ports.signaling}",
                ),
            )
            if (relay != null) {
                addAll(listOf("-relay", "127.0.0.1:${ports.relay}"))
            }
            addAll(listOf("-sniff-timeout", "10s", "-dial-timeout", "5s"))
        }
        return LaunchPlan(
            certificate = certificate(bin, paths, hostsForCertificate(listOfNotNull(host))),
            signaling = signaling,
            relay = relay,
            muxd = muxd,
            advertisedHost = host,
            advertisedPort = if (host == null) null else relayPort,
        )
    }

    /** `[::]:8443` 同时收 IPv4 与 IPv6；`0.0.0.0:8443` 只收 IPv4。 */
    fun wildcard(port: Int, ipv6: Boolean): String = if (ipv6) "[::]:$port" else "0.0.0.0:$port"

    /** 证书 SAN 列表：回环 + 当前所有对外地址（客户端不做主机名校验，但照旧带上更省事）。 */
    fun hostsForCertificate(addresses: List<String>): List<String> =
        (listOf("127.0.0.1", "localhost") + addresses).distinct()
}
