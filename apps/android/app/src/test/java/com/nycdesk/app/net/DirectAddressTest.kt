package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 直连地址的解析（NYCD-163）。
 *
 * 为什么单列一套：`ConnectCode.parseServer` 服务的是信令服务器，按「最后一个冒号」切，
 * 于是 `[fe80::1]:7812` 会被切坏。直连最常见的就是同一台 PC 的局域网地址，
 * IPv6 链路本地在这里不是边角场景 —— 那条用例在下面显式钉住。
 *
 * 造红：把 [DirectAddress.parse] 换回 `ConnectCode.parseServer`，IPv6 三条与空串一条立刻红。
 */
class DirectAddressTest {

    @Test
    fun `主机与端口、IPv4、IPv6 字面量`() {
        assertEquals(DirectAddress.Target("192.168.1.10", 7812), DirectAddress.parse(" 192.168.1.10:7812 "))
        assertEquals(DirectAddress.Target("pc-home.local", 9000), DirectAddress.parse("pc-home.local:9000"))
        // IPv6 必须带方括号：不然「哪个冒号是端口」永远有歧义。
        assertEquals(DirectAddress.Target("fe80::1", 7812), DirectAddress.parse("[fe80::1]:7812"))
        assertEquals(DirectAddress.Target("::1", 443), DirectAddress.parse("[::1]:443"))
    }

    @Test
    fun `显示形态与 pin 键`() {
        assertEquals("192.168.1.10:7812", DirectAddress.parse("192.168.1.10:7812").addr)
        // 显示与键都带方括号：IPv6 的原样拼出来是 `fe80::1:7812`，那个串本身不可解析。
        assertEquals("[fe80::1]:7812", DirectAddress.parse("[fe80::1]:7812").addr)
        assertEquals("[fe80::1]:7812", DirectAddress.parse("[FE80::1]:7812").key)
        assertEquals("pc-home.local:9000", DirectAddress.parse("PC-Home.local:9000").key)
    }

    @Test
    fun `空、缺端口、越界、非法都给一句能照做的错`() {
        assertFormat("", "请填写被控端地址")
        assertFormat("192.168.1.10", "缺少端口")
        assertFormat("192.168.1.10:", "缺少端口")
        assertFormat(":7812", "缺少端口")
        assertFormat("192.168.1.10:99999", "端口越界")
        assertFormat("192.168.1.10:abc", "端口不是数字")
        assertFormat("999.1.2.3:7812", "不合法")
        assertFormat("ABCD-1234@192.168.1.10:7812", "不该有 @")
        assertFormat("http://192.168.1.10:7812", "不要带")
    }

    @Test
    fun `IPv6 写错时说清方括号`() {
        assertFormat("fe80::1:7812", "方括号")
        assertFormat("[fe80::1", "右方括号")
        assertFormat("[fe80::1]7812", "缺少端口")
        assertFormat("[192.168.1.10]:7812", "不是 IPv6")
        assertFormat("[fe80::1%wlan0]:7812", "不是 IPv6")
    }

    @Test
    fun `界面上的两个框合成一个地址`() {
        assertEquals(DirectAddress.Target("192.168.1.10", 7812), DirectAddress.combine(" 192.168.1.10 ", " 7812 "))
        // 用户在地址框里按 IPv6 习惯带了方括号：合成时不许拼成 [[fe80::1]]。
        assertEquals(DirectAddress.Target("fe80::1", 7812), DirectAddress.combine("[fe80::1]", "7812"))
        assertEquals(DirectAddress.Target("fe80::1", 7812), DirectAddress.combine("fe80::1", "7812"))
        assertFormat("", "请填写被控端地址") { DirectAddress.combine(it, "7812") }
    }

    @Test
    fun `端口框空着就是错，不用默认值兜底`() {
        assertFormat("", "请填写被控端端口") { DirectAddress.combine("192.168.1.10", it) }
        assertFormat("  ", "请填写被控端端口") { DirectAddress.combine("192.168.1.10", it) }
        assertFormat("70000", "端口越界") { DirectAddress.combine("192.168.1.10", it) }
    }

    private fun assertFormat(raw: String, contains: String, parse: (String) -> Unit = { DirectAddress.parse(it) }) {
        val message = try {
            parse(raw)
            null
        } catch (e: DirectAddress.FormatException) {
            e.message
        }
        assertTrue("「$raw」应该被拒：$message", message != null)
        assertTrue("「$raw」的文案要包含「$contains」：$message", message!!.contains(contains))
    }
}
