package com.nycdesk.app.view

/**
 * 被控端那一页的「本机网络地址」（规格 §4.2：信令服务器地址 + 本机网络地址，可折叠）。
 *
 * 本端现在还不能当被控端（`ConnectScreen.Capability.ANDROID.controlledDirect/Signaling` 都是
 * false），这一块仍然要有：用户要在桌面端把它填进「被控端地址」，而手机上唯一能查到它
 * 的地方就是这里 —— 让用户去系统的 Wi-Fi 详情里翻 IP，是把一件界面上能做的事推给别处。
 *
 * 纯 Kotlin：枚举网卡在界面层做（`java.net.NetworkInterface`），这里只负责**判哪些能用**
 * 与**怎么排版**，这样「回环/未启用/IPv6 全部滤掉」这条判据能在 JVM 上钉住（[LocalAddressesTest]）。
 */
object LocalAddresses {

    const val EMPTY = "没有可用的局域网地址：先连上 Wi-Fi 或网线，再回来看这里。"

    data class Entry(val iface: String, val host: String)

    /**
     * 这一条能不能给用户看。
     *
     * 只收 IPv4：[Entry.host] 里带 `:` 的是 IPv6，它在本端还没被被控端接受（用户填进
     * `DirectAddress` 要写方括号），列出来只会让人抄错；回环与未启用的网卡同理。
     */
    fun usable(iface: String, host: String, up: Boolean, loopback: Boolean): Boolean =
        up && !loopback && iface.isNotBlank() && host.isNotBlank() && host.indexOf(':') < 0

    /** 多块网卡时一行一块（`wlan0 192.168.1.7`）；同一块网卡只有一个 IPv4 是常态。 */
    fun format(entries: List<Entry>): String =
        if (entries.isEmpty()) {
            EMPTY
        } else {
            entries.joinToString("\n") { it.iface + "  " + it.host }
        }
}
