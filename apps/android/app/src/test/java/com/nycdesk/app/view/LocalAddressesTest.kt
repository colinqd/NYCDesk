package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 本机网络地址（规格 §4.2）：哪些能给人看、怎么排版。
 *
 * 「能不能用」这条判据必须留在纯函数里：枚举网卡在界面层做，而真正会抄错的是
 * 回环地址与 IPv6 字面量 —— 把它们列出来，用户填进主控端就是一条连不上的地址。
 */
class LocalAddressesTest {

    @Test
    fun loopbackDownInterfacesAndIpv6AreNotShown() {
        assertTrue(LocalAddresses.usable("wlan0", "192.168.1.7", up = true, loopback = false))
        assertFalse(LocalAddresses.usable("wlan0", "192.168.1.7", up = false, loopback = false))
        assertFalse(LocalAddresses.usable("lo", "127.0.0.1", up = true, loopback = true))
        assertFalse(LocalAddresses.usable("wlan0", "fe80::1", up = true, loopback = false))
        assertFalse(LocalAddresses.usable("", "192.168.1.7", up = true, loopback = false))
        assertFalse(LocalAddresses.usable("wlan0", "", up = true, loopback = false))
    }

    @Test
    fun formatUsesOneLinePerInterface() {
        assertEquals(
            "wlan0  192.168.1.7\nrmnet0  10.0.0.3",
            LocalAddresses.format(
                listOf(
                    LocalAddresses.Entry("wlan0", "192.168.1.7"),
                    LocalAddresses.Entry("rmnet0", "10.0.0.3"),
                ),
            ),
        )
    }

    @Test
    fun emptyListSaysWhatToDo() {
        assertEquals(LocalAddresses.EMPTY, LocalAddresses.format(emptyList()))
        assertTrue(LocalAddresses.EMPTY.contains("Wi-Fi"))
    }
}
