package com.nycdesk.app.input

import com.nycdesk.app.input.TextDiffPlanner.Action
import org.junit.Assert.*
import org.junit.Test

/**
 * 扫描码反查 + 文本差异规划的纯逻辑单测。
 *
 * 为什么只测这两个纯函数：它们原来是被 `SoftKeyboardBridge` 的 TextWatcher 驱动的，
 * 而 `Editable` 在 JVM 单测里是桩实现；把差异算法与扫描码表抽成纯函数之后，最容易出错的
 * 部分（漏字、重发、顺序错乱、Shift 组合）可以完全离线钉死。
 *
 * COL-265 起 `SoftKeyboardBridge` 已删除（键盘面板改成「本地写完点发送」，不再有逐字符
 * 发送的接线），但**这张表与这套差异语义仍然是发送端的契约**：`KeyboardComposer` 的
 * 每一块动作都由 [TextDiffPlanner.emit] 算出来，所以本文件断言的东西一个字都没放松。
 */
class TextDiffPlannerTest {

    private fun keys(actions: List<Action>): List<String> =
        actions.filterIsInstance<Action.Key>().map {
            "key:${it.scanCode}:${if (it.down) "down" else "up"}"
        }

    private fun texts(actions: List<Action>): List<String> =
        actions.filterIsInstance<Action.Text>().map { "text:${it.text}:${it.replaceLen}" }

    // ---- ScanCodes：字符 → 扫描码 ----

    @Test
    fun `字母与数字映射到正确扫描码`() {
        assertEquals(0x1E to false, ScanCodes.forChar('a'))
        assertEquals(0x1E to true, ScanCodes.forChar('A'))
        assertEquals(0x2C to false, ScanCodes.forChar('z'))
        assertEquals(0x02 to false, ScanCodes.forChar('1'))
        assertEquals(0x0B to false, ScanCodes.forChar('0'))
        assertEquals(ScanCodes.SPACE to false, ScanCodes.forChar(' '))
        assertEquals(ScanCodes.ENTER to false, ScanCodes.forChar('\n'))
    }

    @Test
    fun `Shift 符号复用数字键并标记需要 Shift`() {
        assertEquals(0x02 to true, ScanCodes.forChar('!'))
        assertEquals(0x03 to true, ScanCodes.forChar('@'))
        assertEquals(0x0B to true, ScanCodes.forChar(')'))
    }

    @Test
    fun `中文与 emoji 不可用按键表达`() {
        assertNull(ScanCodes.forChar('你'))
        assertNull(ScanCodes.forChar('好'))
        assertNull(ScanCodes.forChar('\uD83D')) // emoji 代理对高位
        assertTrue(!ScanCodes.isTypableAscii('你'))
        assertTrue(ScanCodes.isTypableAscii('a'))
    }

    @Test
    fun `纯 ASCII 文本能完整拆成击键序列`() {
        val plan = ScanCodes.planForText("Hi!")
        assertEquals(3, plan!!.size)
        assertEquals(0x23 to true, ScanCodes.forChar('H'))
        assertEquals(0x17 to false, ScanCodes.forChar('i'))
        assertEquals(0x02 to true, ScanCodes.forChar('!'))
    }

    @Test
    fun `含中文的文本整体返回 null，要求改走文本通道`() {
        assertNull(ScanCodes.planForText("hi你"))
        assertNull(ScanCodes.planForText("你好"))
        assertNull(ScanCodes.planForText("a你b"))
    }

    @Test
    fun `方向键带 E0 扩展位`() {
        // 漏掉 E0 位会被注入成小键盘数字，这是最难查的一类 bug。
        assertEquals(0x4B or ScanCodes.EXTENDED, ScanCodes.ARROW_LEFT)
        assertEquals(0x4D or ScanCodes.EXTENDED, ScanCodes.ARROW_RIGHT)
        assertEquals(0x48 or ScanCodes.EXTENDED, ScanCodes.ARROW_UP)
        assertEquals(0x50 or ScanCodes.EXTENDED, ScanCodes.ARROW_DOWN)
        assertTrue(ScanCodes.ARROW_LEFT and ScanCodes.EXTENDED != 0)
    }

    // ---- 差异规划 ----

    @Test
    fun `ASCII 追加产生 down 与 up 配对`() {
        val actions = TextDiffPlanner.plan("", "a")
        assertEquals(listOf("key:30:down", "key:30:up"), keys(actions))
        assertTrue(texts(actions).isEmpty())
    }

    @Test
    fun `大写字母先按 Shift 再发键再抬 Shift`() {
        val actions = TextDiffPlanner.plan("", "A")
        assertEquals(
            listOf(
                "key:${ScanCodes.LEFT_SHIFT}:down",
                "key:30:down",
                "key:30:up",
                "key:${ScanCodes.LEFT_SHIFT}:up",
            ),
            keys(actions),
        )
    }

    @Test
    fun `中文整段走文本通道，不混发按键`() {
        val actions = TextDiffPlanner.plan("", "你好")
        assertEquals(listOf("text:你好:0"), texts(actions))
        assertTrue(keys(actions).isEmpty())
    }

    @Test
    fun `中英混合整段走文本通道，保持字符顺序`() {
        val actions = TextDiffPlanner.plan("", "a你b")
        // 关键：不做「a 走按键、你 走文本、b 走按键」的混发——两条通道投递粒度
        // 不同，混发会让顺序错乱。整段走文本，顺序天然正确。
        assertEquals(listOf("text:a你b:0"), texts(actions))
        assertTrue(keys(actions).isEmpty())
    }

    @Test
    fun `追加只发新增部分`() {
        val actions = TextDiffPlanner.plan("a", "ab")
        assertEquals(listOf("key:48:down", "key:48:up"), keys(actions))
    }

    @Test
    fun `退格删除发出对应次数的 Backspace`() {
        val actions = TextDiffPlanner.plan("abc", "a")
        // 删了 2 个字符 → 2 次退格，每次 down+up。
        assertEquals(
            listOf(
                "key:${ScanCodes.BACKSPACE}:down",
                "key:${ScanCodes.BACKSPACE}:up",
                "key:${ScanCodes.BACKSPACE}:down",
                "key:${ScanCodes.BACKSPACE}:up",
            ),
            keys(actions),
        )
    }

    @Test
    fun `中间替换先退格再补发`() {
        // "abc" → "aXc"：公共前缀 1，删 2 个尾部，再补 "Xc"。
        val actions = TextDiffPlanner.plan("abc", "aXc")
        val downKeys = keys(actions).filter { it.endsWith(":down") }
        // 2 次退格 down + Shift down + X down + c down = 5 次 down
        // （X 是大写，必须先按下 Shift）。
        assertEquals(5, downKeys.size)
        // 前两次必须是退格。
        assertEquals("key:${ScanCodes.BACKSPACE}:down", downKeys[0])
        assertEquals("key:${ScanCodes.BACKSPACE}:down", downKeys[1])
        // 第三次是 Shift，然后才是 X（0x2D）。
        assertEquals("key:${ScanCodes.LEFT_SHIFT}:down", downKeys[2])
        assertEquals("key:45:down", downKeys[3]) // X = 0x2D = 45
    }

    @Test
    fun `内容未变化时不产生任何动作`() {
        assertTrue(TextDiffPlanner.plan("abc", "abc").isEmpty())
    }

    @Test
    fun `清空输入全部变成退格，不发文本`() {
        val actions = TextDiffPlanner.plan("abc", "")
        assertEquals(6, keys(actions).size)
        assertTrue(texts(actions).isEmpty())
    }

    @Test
    fun `空串起点打中文不发任何按键`() {
        val actions = TextDiffPlanner.plan("", "中")
        assertEquals(1, actions.size)
        assertTrue(actions[0] is Action.Text)
    }

    @Test
    fun `文本分帧只让首块保留 replaceLen 且不拆代理对`() {
        val parts = TextDiffPlanner.textActions("你好".repeat(300), replaceLen = 5)
        assertEquals("只有首块保留回改长度，后续纯追加", listOf(5, 0, 0), parts.map { it.replaceLen })
        assertEquals(600, parts.sumOf { it.text.length })
        val astral = String(Character.toChars(0x10000))
        val surrogate = TextDiffPlanner.textActions("a" + astral.repeat(300), replaceLen = 2)
        assertEquals(listOf(2, 0, 0), surrogate.map { it.replaceLen })
        for (part in surrogate.dropLast(1)) {
            assertFalse("帧尾不得停在孤立高代理上", Character.isHighSurrogate(part.text.last()))
        }
        assertEquals("a" + astral.repeat(300), surrogate.joinToString("") { it.text })
        assertEquals(listOf("text:短:3"), texts(TextDiffPlanner.textActions("短", 3)))
    }

    @Test
    fun `公共前缀长度计算正确`() {
        assertEquals(2, TextDiffPlanner.commonPrefixLength("abcd", "abXY"))
        assertEquals(0, TextDiffPlanner.commonPrefixLength("abc", "xyz"))
        assertEquals(3, TextDiffPlanner.commonPrefixLength("abc", "abc"))
        assertEquals(3, TextDiffPlanner.commonPrefixLength("abc", "abcdef"))
        assertEquals(0, TextDiffPlanner.commonPrefixLength("", "abc"))
    }
}
