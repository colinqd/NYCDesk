package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「一个输入框」的解析（方案 §2 三种形式 × §3 规范化）。
 *
 * 夹具用的是**方案里公布的共享向量**（ABCD-1234 / abcd1234 / ABCD 1234 / 123695 通过；
 * abc1234 与 ABCD123 拒绝），不是这里另编的数据：三端判定要一致，向量就必须是同一份。
 */
class ConnectCodeTest {

    @Test
    fun normalize_foldsCaseSpacesAndHyphens() {
        // 用户抄码时会带上连字符与空格，大小写也随心：这三样都不该影响判定。
        assertEquals("ABCD1234", ConnectCode.normalize("ABCD-1234"))
        assertEquals("ABCD1234", ConnectCode.normalize("abcd1234"))
        assertEquals("ABCD1234", ConnectCode.normalize("ABCD 1234"))
        assertEquals("ABCD1234", ConnectCode.normalize("  ab-cd 12-34 "))
        // 旧码走同一条规范化：数字没有大小写，长度仍是 6。
        assertEquals("123695", ConnectCode.normalize("123 695"))
    }

    @Test
    fun validVectors_pass() {
        // Captain 2026-12-03 定的共享向量：生成侧用 31 字符集，解析侧接受 A-Z0-9、长度 6 或 8。
        for (raw in listOf("ABCD-1234", "abcd1234", "ABCD 1234", "123695", "ABCD2345")) {
            assertEquals("规范化后应当合法：$raw", true, ConnectCode.isValid(ConnectCode.normalize(raw)))
        }
    }

    @Test
    fun invalidVectors_areRejected() {
        // 长度 7 / 长度 9 / 下划线不是分隔符（规范化后留下非法字符）/ 空串。
        for (raw in listOf("abc1234", "ABCD123", "ABCD-12345", "ABCD_1234", "")) {
            assertFalse("必须拒绝：$raw", ConnectCode.isValid(ConnectCode.normalize(raw)))
        }
    }

    @Test
    fun ambiguousCharacters_areExcludedFromGenerationButAcceptedForIssuedCodes() {
        // 生成字符集去掉了 0/O/1/I/L（手抄最容易错的那几个）……
        for (ch in "0O1IL") {
            assertFalse("生成字符集不该含 '$ch'", ch in ConnectCode.ALPHABET)
        }
        assertEquals("方案公布的生成字符集长度", 31, ConnectCode.ALPHABET.length)
        // ……但接受侧必须放开：方案公布的共享向量 ABCD-1234 与验收判据 abcd-1234 本身就含 '1'。
        // 收紧到生成字符集会让这两条判据永远不可能通过。
        assertTrue(ConnectCode.isValid(ConnectCode.normalize("ABCD-1234")))
        assertTrue(ConnectCode.isValid("ABC01234"))
    }

    @Test
    fun display_groupsNewCodesAndLeavesLegacyOnes() {
        assertEquals("ABCD-1234", ConnectCode.display("ABCD1234"))
        // 旧 6 位码宿主那边是连写的，多插一个连字符反而对不上它打印出来的样子。
        assertEquals("123695", ConnectCode.display("123695"))
    }

    @Test
    fun parse_codeOnly_usesNoServer() {
        val parsed = ConnectCode.parse(" abcd-1234 ")
        assertEquals("ABCD1234", parsed.code)
        assertNull("只给码时不该自带服务器（用当前选中的那台）", parsed.server)
    }

    @Test
    fun parse_codeWithServer_carriesBoth() {
        val parsed = ConnectCode.parse("abcd-1234@127.0.0.1:9443")
        assertEquals("ABCD1234", parsed.code)
        assertEquals("127.0.0.1:9443", parsed.server!!.addr)
        assertTrue(parsed.carriesServer)
    }

    @Test
    fun parse_emptyInputIsNotAnError() {
        // 空输入 = 用界面上已有的值（自动化 intent 走的就是这条路），不是格式错误。
        val parsed = ConnectCode.parse("   ")
        assertNull(parsed.code)
        assertNull(parsed.server)
    }

    @Test
    fun parse_badFormsFailWithActionableMessages() {
        assertFails("两个 @") { ConnectCode.parse("ABCD1234@a.com:1@b.com:2") }
        assertFails("缺码") { ConnectCode.parse("@127.0.0.1:9443") }
        assertFails("缺服务器") { ConnectCode.parse("ABCD1234@") }
        assertFails("缺端口") { ConnectCode.parse("ABCD1234@nyc.example.com") }
        assertFails("端口越界") { ConnectCode.parse("ABCD1234@nyc.example.com:70000") }
        assertFails("端口不是数字") { ConnectCode.parse("ABCD1234@nyc.example.com:https") }
        assertFails("码里含非字母数字字符") { ConnectCode.parse("ABCD123!") }
        assertFails("码过长") { ConnectCode.parse("ABCD12345") }
    }

    @Test
    fun parseServerText_acceptsBareAddressOrWholeString() {
        assertEquals("nyc.example.com:8443", ConnectCode.parseServerText("nyc.example.com:8443").addr)
        // 用户多半是把宿主打印的整条串贴进来：「添加服务器」不该逼他先删掉前半段。
        assertEquals("10.0.0.5:9443", ConnectCode.parseServerText("ABCD-1234@10.0.0.5:9443").addr)
        assertFails("空") { ConnectCode.parseServerText(" ") }
        assertFails("没有端口") { ConnectCode.parseServerText("nyc.example.com") }
    }

    private fun assertFails(why: String, block: () -> Unit) {
        try {
            block()
            throw AssertionError("应当报格式错误：$why")
        } catch (e: ConnectCode.FormatException) {
            assertTrue("错误文案不能为空（$why）", e.message!!.isNotBlank())
        }
    }
}
