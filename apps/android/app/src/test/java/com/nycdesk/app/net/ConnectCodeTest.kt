package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「一个输入框」的解析 + 配对码的规范化与格式。
 *
 * **向量直接读 `tests/fixtures/paircode_vectors.json`**（与 C++/Go/Dart 三个测试同一份文件）：
 * 四端各写一份实现是必然的，但「什么算同一个码」只能有一个来源。这里不许再写硬编码清单 ——
 * 改规则就改那份文件，四个测试会同时红。
 *
 * 2026-12-09 的规则（Captain 定稿）：规范化只删 U+0020/U+002D 并折叠 ASCII a-z；
 * 长度 6–64 个码点；拒绝其它空白、控制字符与 `@`，且必须点名那一个字符。
 */
class ConnectCodeTest {

    private val fixture: Map<*, *> = loadFixture()

    private fun loadFixture(): Map<*, *> {
        // 从工作目录往上找：Gradle 的测试工作目录随模块与 IDE 而变，写死相对层级迟早错。
        var directory: File? = File(System.getProperty("user.dir")).absoluteFile
        while (directory != null) {
            val candidate = File(directory, "tests/fixtures/paircode_vectors.json")
            if (candidate.isFile) {
                @Suppress("UNCHECKED_CAST")
                return Json.parse(candidate.readText(Charsets.UTF_8)) as Map<*, *>
            }
            directory = directory.parentFile
        }
        throw AssertionError("找不到 tests/fixtures/paircode_vectors.json（从 ${System.getProperty("user.dir")} 往上找）")
    }

    @Test
    fun `共享向量里的每一条都与实现一致`() {
        val vectors = fixture["vectors"] as List<*>
        assertTrue("向量文件被削过：只有 ${vectors.size} 条", vectors.size >= 20)
        var checked = 0
        for (raw in vectors) {
            val item = raw as Map<*, *>
            val input = item["input"] as String
            val normalized = item["normalized"] as String
            val ok = item["ok"] as Boolean
            val why = item["why"] as String
            val expectedProblem = item["error_contains"] as String?

            val code = ConnectCode.normalize(input)
            val problem = ConnectCode.problem(code)
            assertEquals("合法性不符：$input（$why）", ok, problem == null)
            if (ok) {
                assertEquals("规范形式不符：$input（$why）", normalized, code)
                // 规范形式必须幂等：再规范化一次还是它（否则有一次比较会落到另一侧）。
                assertEquals("不幂等：$input（$why）", code, ConnectCode.normalize(code))
            } else {
                assertNotNull("应被拒却没有原因：$input（$why）", problem)
                if (expectedProblem != null) {
                    assertTrue(
                        "文案没点名 $expectedProblem：$input 得到「$problem」（$why）",
                        problem!!.contains(expectedProblem),
                    )
                }
            }
            checked++
        }
        assertTrue("一条向量都没跑", checked > 0)
    }

    @Test
    fun `常量与向量文件对得上`() {
        // 这个 JSON 解析器把数字读成 Long：比之前先转 Int，否则断言比的是两个不同类型。
        assertEquals(ConnectCode.MIN_LENGTH, (fixture["min_length"] as Number).toInt())
        assertEquals(ConnectCode.MAX_LENGTH, (fixture["max_length"] as Number).toInt())
        assertEquals(ConnectCode.CODE_LENGTH, (fixture["new_length"] as Number).toInt())
        assertEquals(ConnectCode.ALPHABET, fixture["generation_alphabet"])
    }

    @Test
    fun `长度按码点算——全角 6 个字是 6 位而不是 18 位`() {
        // 这条最容易在四端之间漂：Kotlin 的 String.length 是 UTF-16 单元，全角字母是 1 个单元；
        // 但 C++/Go 用字节数就会得出 18。向量文件里那条全角用例守的就是这件事。
        assertEquals(6, ConnectCode.normalize("ａｂｃｄｅｆ").codePointCount(0, ConnectCode.normalize("ａｂｃｄｅｆ").length))
        assertNull(ConnectCode.problem(ConnectCode.normalize("ａｂｃｄｅｆ")))
        assertNotNull("全角 5 个字仍是 5 位", ConnectCode.problem(ConnectCode.normalize("ａｂｃｄｅ")))
    }

    @Test
    fun `display 只对 8 位分组，短码原样`() {
        assertEquals("ABCD-1234", ConnectCode.display("ABCD1234"))
        assertEquals("123695", ConnectCode.display("123695"))
        assertEquals("ABCDE2345", ConnectCode.display("ABCDE2345"))
    }

    @Test
    fun `parse 支持码带特殊字符，并按最后一个 @ 分隔`() {
        val parsed = ConnectCode.parse("aB3!x9@127.0.0.1:9443")
        assertEquals("AB3!X9", parsed.code)
        assertEquals("127.0.0.1:9443", parsed.server!!.addr)

        // 空格与连字符在码里被吃掉：两种写法归一后是同一个码。
        assertEquals(ConnectCode.parse("aB3! x9").code, ConnectCode.parse("aB3!-x9").code)
    }

    @Test
    fun `parse 的拒绝要说清是哪一种问题`() {
        assertFails("缺码") { ConnectCode.parse("@127.0.0.1:9443") }
        assertFails("缺服务器") { ConnectCode.parse("ABCD1234@") }
        assertFails("缺端口") { ConnectCode.parse("ABCD1234@nyc.example.com") }
        assertFails("端口越界") { ConnectCode.parse("ABCD1234@nyc.example.com:70000") }
        assertFails("码太短") { ConnectCode.parse("ABCD1@nyc.example.com:9443") }
        // 两段里都有 @：不猜哪一个是分隔符。
        assertFails("两个 @") { ConnectCode.parse("ABCD1234@a.com:1@b.com:2") }
        // @ 不能进码（它是连接串的分隔符）：判据在 problem() 里，parse() 只会把它当分隔符。
        val atProblem = ConnectCode.problem(ConnectCode.normalize("AB@CD1234"))
        assertNotNull("码里的 @ 必须被拒", atProblem)
        assertTrue("要点名 @：$atProblem", atProblem!!.contains("@"))
    }

    @Test
    fun `空输入不是错误`() {
        val parsed = ConnectCode.parse("   ")
        assertNull(parsed.code)
        assertNull(parsed.server)
    }

    @Test
    fun `parseServerText 接受裸地址或整条串`() {
        assertEquals("nyc.example.com:8443", ConnectCode.parseServerText("nyc.example.com:8443").addr)
        assertEquals("10.0.0.5:9443", ConnectCode.parseServerText("ABCD-1234@10.0.0.5:9443").addr)
        assertFails("空") { ConnectCode.parseServerText(" ") }
        assertFails("没有端口") { ConnectCode.parseServerText("nyc.example.com") }
    }


    @Test
    fun `生成字符集里的任意码都能被受理`() {
        // 「Android 能生成的码，宿主一定受理」的一对一断言：生成长度 8 落在 6–64 里，
        // 且生成表里没有空白/控制字符/@。
        assertEquals(31, ConnectCode.ALPHABET.length)
        for (ch in ConnectCode.ALPHABET) {
            val code = ch.toString().repeat(ConnectCode.CODE_LENGTH)
            assertNull("可生成的码 $code 被拒", ConnectCode.problem(code))
        }
    }

    @Test
    fun `码太长时说的是上限而不是长度不对`() {
        val long = "A".repeat(ConnectCode.MAX_LENGTH + 1)
        val problem = ConnectCode.problem(long)
        assertNotNull(problem)
        assertTrue("要点名上限：$problem", problem!!.contains(ConnectCode.MAX_LENGTH.toString()))
        assertNull("正好 64 位要合法", ConnectCode.problem("A".repeat(ConnectCode.MAX_LENGTH)))
    }

    @Test
    fun `三类非法字符各有一句点名的话`() {
        val tab = ConnectCode.problem("ABCDE	2345")
        assertTrue("制表符要点名 U+0009：$tab", tab!!.contains("U+0009"))
        val nbsp = ConnectCode.problem("ABCDE 2345")
        assertTrue("NBSP 要点名 U+00A0：$nbsp", nbsp!!.contains("U+00A0"))
        val control = ConnectCode.problem("ABCDE" + ' ' + "2345")
        assertTrue("NUL 要点名 U+0000：$control", control!!.contains("U+0000"))
    }

    private fun assertFails(why: String, block: () -> Unit) {
        try {
            block()
        } catch (_: ConnectCode.FormatException) {
            return
        }
        throw AssertionError("应当拒绝：$why")
    }
}
