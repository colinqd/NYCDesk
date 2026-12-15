package com.nycdesk.app.net

import org.junit.Assert.*
import org.junit.Test

/**
 * TOFU 存储与「身份变了」的判定（方案 §P0「TLS 改 TOFU」）。
 *
 * 这里钉三件事：记录能落盘再读回、第一次见与一致各走哪条分支、**变了的时候必须报 CHANGED
 * 而不是拒绝**（变成拒绝就等于「自建服务器换了张自签证书就永远连不上」）。
 */
class TofuStoreTest {

    private val pinA = "a".repeat(64)
    private val pinB = "b".repeat(64)

    @Test
    fun decide_firstUseWhenNoRecord() {
        val decision = TofuStore.decide(knownPin = null, presentedPin = pinA)
        assertEquals(TofuStore.Verdict.FIRST_USE, decision.verdict)
        assertNull("首次信任没有「旧的」可比", decision.knownPin)
        assertEquals(pinA, decision.presentedPin)
    }

    @Test
    fun decide_matchWhenSameIdentity() {
        assertEquals(TofuStore.Verdict.MATCH, TofuStore.decide(pinA, pinA).verdict)
        // 十六进制大小写不敏感：同一张证书被不同工具写成大写不该算「身份变了」。
        assertEquals(TofuStore.Verdict.MATCH, TofuStore.decide(pinA.uppercase(), pinA).verdict)
    }

    @Test
    fun decide_changedWhenDifferentIdentity() {
        val decision = TofuStore.decide(pinA, pinB)
        assertEquals(TofuStore.Verdict.CHANGED, decision.verdict)
        assertEquals("提示里要能同时给出新旧两个前缀", "aaaaaaaa", decision.oldPrefix)
        assertEquals("bbbbbbbb", decision.newPrefix)
    }

    @Test
    fun decodeRejectsMalformedDocumentInsteadOfPretendingEmpty() {
        // 读不出来 ≠ 一条记录都没有：后者会被当成首次信任静默重新信任，调用方必须能区分。
        try {
            TofuStore.decode("[1,2,3]")
            throw AssertionError("根节点不是对象时必须抛异常")
        } catch (e: IllegalArgumentException) {
            assertEquals(true, e.message!!.contains("JSON 对象"))
        }
    }

    @Test
    fun decodeRejectsPartialCorruptionInsteadOfSilentlyDroppingTrustRecords() {
        val text = """
            {"records":[
              {"addr":"a.example:1","pin":"$pinA","first_seen":1700000000000},
              {"addr":"b.example:2","pin":"not-a-pin","first_seen":1},
              {"addr":"c.example:3","pin":"$pinA"},
              {"nope":true}
            ]}
        """.trimIndent()
        try {
            TofuStore.decode(text)
            throw AssertionError("部分损坏不能被当成完整的信任库")
        } catch (e: IllegalArgumentException) {
            assertTrue(e.message!!.contains("第 2 条记录"))
        }
    }

    @Test
    fun decodeRejectsBlankStoredValueAndDuplicateAddresses() {
        try {
            TofuStore.decode("   ")
            throw AssertionError("已存储的空白字符串不能当成首次安装")
        } catch (e: IllegalArgumentException) {
            assertTrue(e.message!!.contains("为空"))
        }
        val duplicate = """{"records":[{"addr":"a.example:1","pin":"$pinA"},{"addr":"a.example:1","pin":"$pinB"}]}"""
        try {
            TofuStore.decode(duplicate)
            throw AssertionError("重复地址不能静默覆盖旧身份")
        } catch (e: IllegalArgumentException) {
            assertTrue(e.message!!.contains("重复地址"))
        }
    }

    @Test
    fun decodeRejectsBlankStoredContent() {
        try {
            TofuStore.decode("   ")
            throw AssertionError("已写入的空白内容必须视为损坏")
        } catch (e: IllegalArgumentException) {
            assertTrue(e.message!!.contains("内容为空"))
        }
    }

    @Test
    fun decodeRejectsMissingOrWrongRecordsField() {
        for (invalid in listOf("{}", "{\"records\":null}", "{\"records\":{}}")) {
            try {
                TofuStore.decode(invalid)
                throw AssertionError("必须拒绝缺失或类型错误的 records: $invalid")
            } catch (e: IllegalArgumentException) {
                assertTrue(e.message!!.contains("records"))
            }
        }
    }

    @Test
    fun encodeDecodeRoundTrip() {
        val records = mapOf(
            "127.0.0.1:9443" to TofuStore.Record(pinA, 1700000000000L),
            "nyc.example.com:8443" to TofuStore.Record(pinB, 0L),
        )
        val restored = TofuStore.decode(TofuStore.encode(records))
        assertEquals(records, restored)
    }

    @Test
    fun nullAndExplicitEmptyRecordsDecodeToNoRecords() {
        // null 表示从未写入（首次安装）；空白字符串是已写入但损坏的状态，必须 fail closed。
        assertEquals(0, TofuStore.decode(null).size)
        assertEquals(0, TofuStore.decode("{\"records\":[]}").size)
    }

    @Test
    fun prefixIsEightCharactersAndNeverPads() {
        assertEquals("aaaaaaaa", TofuStore.prefix(pinA))
        assertEquals(8, TofuStore.prefix(pinA).length)
        // 短于 8 位时原文返回：补位会造出「看起来更像」的假前缀。
        assertEquals("abc", TofuStore.prefix("abc"))
    }
}
