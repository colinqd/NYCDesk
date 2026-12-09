package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「一个输入框」的解析（方案 §2 三种形式 × §3 规范化）。
 *
 * 受理判据与宿主/服务端/桌面设置页是**同一条**（用户 2026-12-09 定）：规范化后长度 ≥ 6、
 * 字符不限。夹具取自 tests/fixtures/paircode_vectors.json 的同一批向量 —— 三端判定要一致，
 * 向量就必须是同一份。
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
        // 共享向量里合法的那些：6 位、7 位、8 位、9 位、带特殊字符，都必须受理。
        for (raw in listOf(
            "ABCD-1234", "abcd1234", "ABCD 1234", "123695", "ABCD2345",
            "abc1234", "ABCD123", "ABCD12345", "ABCD_1234", "abc!@#123", "a b c d e f",
        )) {
            assertEquals("规范化后应当合法：$raw", true, ConnectCode.isValid(ConnectCode.normalize(raw)))
        }
    }

    @Test
    fun invalidVectors_areRejected() {
        // 反例只剩「不够长」：5 位及以下（空格与连字符不计入）。
        for (raw in listOf("12345", "ab-12", "a-b-c-d", "     -  ", "")) {
            assertFalse("必须拒绝：$raw", ConnectCode.isValid(ConnectCode.normalize(raw)))
        }
    }

    @Test
    fun specialCharacters_areKeptAndCaseStillFolded() {
        // 用户 2026-12-09：字母、数字、特殊字符都收。空格与连字符仍不计入（抄写容错）。
        assertEquals("ABC!@#123", ConnectCode.normalize("abc!@#123"))
        assertEquals("ABCD1234", ConnectCode.normalize("AB-CD 1234"))
        assertTrue(ConnectCode.isValid("ABCDEFGHIJKLMNOPQRSTUVWXYZ"))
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
        assertFails("码太短") { ConnectCode.parse("ABCD1@nyc.example.com:9443") }
        // 特殊字符与更长的码现在都合法：@ 按**最后一个**分隔，码里的 @ 不再被当成两个分隔符。
        assertEquals("ABCD123!", ConnectCode.parse("abcd123!@nyc.example.com:9443").code)
        assertEquals("ABCD12345", ConnectCode.parse("ABCD12345").code)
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
