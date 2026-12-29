package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Test

/**
 * 键盘面板「本地缓冲 → 点发送」的语义（COL-265），纯 JVM 钉死。
 *
 * 为什么这一组必须在纯逻辑层：用户报的两件事（回车被吞、逐字符实时发送）都不是渲染问题，
 * 而是「什么时候把字送到远端」这条时序。把它放进 `Editable`/`TextWatcher` 里测，只能证明
 * 「某个控件回调被调用」，证明不了「远端收到了什么、按什么顺序、失败时留下了什么」。
 */
class KeyboardComposerTest {

    /** 假远端：记录收到的动作序列，可以指定「第几次投递时失败」。 */
    private class FakeRemote {
        val sequence = ArrayList<String>()
        val texts = ArrayList<String>()
        var deliveries = 0
        var failAt = -1

        fun deliver(chunk: KeyboardComposer.Chunk) {
            if (failAt >= 0 && deliveries == failAt) throw java.io.IOException("socket closed")
            deliveries++
            for (action in chunk.actions) {
                when (action) {
                    is TextDiffPlanner.Action.Key ->
                        sequence.add("${action.scanCode}:${if (action.down) "down" else "up"}")
                    is TextDiffPlanner.Action.Text -> {
                        sequence.add("text:${action.text}:${action.replaceLen}")
                        texts.add(action.text)
                    }
                }
            }
        }
    }

    private fun composer() = KeyboardComposer()

    // ---------- 用例①：本地编辑期零发送 ----------

    @Test
    fun `本地编辑期一个包都不发`() {
        val remote = FakeRemote()
        val composer = composer()
        for (draft in listOf("h", "he", "hel", "hell", "hello", "hello\n", "hello\nworld")) {
            composer.edit(draft)
        }
        assertEquals("编辑期不许有任何投递", 0, remote.deliveries)
        assertTrue("编辑期不许产生任何动作", remote.sequence.isEmpty())
        assertEquals("草稿就是用户写的全部内容", "hello\nworld", composer.draft)
        assertNull("编辑期不该有状态提示", composer.notice)
    }

    // ---------- 用例②：点发送后逐字符、按序、换行正确 ----------

    @Test
    fun `发送后动作序列与文本逐字符一致且顺序正确`() {
        val remote = FakeRemote()
        val composer = composer()
        composer.edit("ab\n")
        val result = composer.send { chunk -> remote.deliver(chunk) }

        // 期望值从生产者那一侧取（ScanCodes），不在这里另抄一份扫描码。
        val a = ScanCodes.forChar('a')!!.first
        val b = ScanCodes.forChar('b')!!.first
        val enter = ScanCodes.forChar('\n')!!.first
        assertEquals(
            listOf(
                "$a:down", "$a:up",
                "$b:down", "$b:up",
                "$enter:down", "$enter:up",
            ),
            remote.sequence,
        )
        assertEquals(KeyboardComposer.Result.Sent(3), result)
        assertEquals("换行必须是 Enter 扫描码，不能走文本通道", ScanCodes.ENTER, enter)
    }

    @Test
    fun `中文整段走文本通道，顺序不变`() {
        val remote = FakeRemote()
        val composer = composer()
        composer.edit("你好\n")
        composer.send { chunk -> remote.deliver(chunk) }
        assertEquals(listOf("text:你好\n:0"), remote.sequence)
    }

    @Test
    fun `锁存的修饰键包在每一块上`() {
        val remote = FakeRemote()
        val composer = composer()
        composer.edit("ab")
        composer.send(setOf(ScanCodes.LEFT_CTRL)) { chunk -> remote.deliver(chunk) }
        val ctrl = ScanCodes.LEFT_CTRL
        val a = ScanCodes.forChar('a')!!.first
        assertEquals(
            listOf(
                "$ctrl:down", "$a:down", "$a:up", "$ctrl:up",
                "$ctrl:down", "${ScanCodes.forChar('b')!!.first}:down",
                "${ScanCodes.forChar('b')!!.first}:up", "$ctrl:up",
            ),
            remote.sequence,
        )
    }

    // ---------- 用例③：发送成功后输入框为空 ----------

    @Test
    fun `发送成功后草稿清空并给出成功提示`() {
        val remote = FakeRemote()
        val composer = composer()
        composer.edit("echo hi")
        composer.send { chunk -> remote.deliver(chunk) }
        assertEquals("", composer.draft)
        assertFalse(composer.failed)
        assertTrue("提示要能读出「发了几个字」：${composer.notice}", composer.notice!!.contains("已发送 7"))
    }

    @Test
    fun `空草稿点发送不发包也不清空`() {
        val remote = FakeRemote()
        val composer = composer()
        val result = composer.send { chunk -> remote.deliver(chunk) }
        assertEquals(KeyboardComposer.Result.Empty, result)
        assertEquals("", composer.draft)
        assertEquals(0, remote.deliveries)
        assertTrue("空输入也要有回音", composer.notice!!.contains("空"))
    }

    // ---------- 用例④：发送失败保留文本 + 可见提示 ----------

    @Test
    fun `第一个字符就失败时整段保留`() {
        val remote = FakeRemote().apply { failAt = 0 }
        val composer = composer()
        composer.edit("hello")
        val result = composer.send { chunk -> remote.deliver(chunk) }
        assertEquals("hello", composer.draft)
        assertTrue(composer.failed)
        assertTrue("失败要有可见提示：${composer.notice}", composer.notice!!.contains("发送失败"))
        assertEquals(KeyboardComposer.Result.Failed(0, 5, "socket closed"), result)
    }

    @Test
    fun `中途失败时只保留没发出去的部分`() {
        val remote = FakeRemote().apply { failAt = 2 }
        val composer = composer()
        composer.edit("abc")
        composer.send { chunk -> remote.deliver(chunk) }
        assertEquals("只发出去 a、b 两个字符，剩下的不许丢也不许重发", "c", composer.draft)
        assertTrue(composer.failed)
    }

    @Test
    fun `失败后重试只发剩下的字符`() {
        val remote = FakeRemote().apply { failAt = 2 }
        val composer = composer()
        composer.edit("abc")
        composer.send { chunk -> remote.deliver(chunk) }
        remote.failAt = -1
        remote.sequence.clear()
        composer.send { chunk -> remote.deliver(chunk) }
        val c = ScanCodes.forChar('c')!!.first
        assertEquals(listOf("$c:down", "$c:up"), remote.sequence)
        assertEquals("", composer.draft)
    }

    @Test
    fun `会话断开（deliver 抛）也保留文本并提示`() {
        val composer = composer()
        composer.edit("x")
        composer.send { throw IllegalStateException("会话未连接") }
        assertEquals("x", composer.draft)
        assertTrue(composer.notice!!.contains("会话未连接"))
        assertTrue(composer.failed)
    }

    @Test
    fun `清空草稿不发包`() {
        val remote = FakeRemote()
        val composer = composer()
        composer.edit("abc")
        composer.clear()
        assertEquals("", composer.draft)
        assertEquals(0, remote.deliveries)
        assertNull(composer.notice)
    }

    // ---------- 长文本分帧（用户 2026-12-28：长文本要分帧连续发） ----------

    @Test
    fun `超长中文草稿分帧连续发送且不丢字`() {
        val remote = FakeRemote()
        val composer = composer()
        val draft = "你好".repeat(300) // 600 个 UTF-16 码元
        composer.edit(draft)
        val result = composer.send { chunk -> remote.deliver(chunk) }
        assertTrue("分帧发送也必须整体成功", result is KeyboardComposer.Result.Sent)
        assertEquals("600 码元按每帧 256 要切 3 帧", 3, remote.texts.size)
        assertEquals("分帧不许丢字、不许重字", draft, remote.texts.joinToString(""))
        assertTrue(
            "每一帧都不得超上限",
            remote.texts.all { it.length <= KeyboardComposer.TEXT_FRAME_MAX_UNITS },
        )
        assertTrue(
            "只有首帧允许携带回改长度，其余帧必须纯追加",
            remote.sequence.filter { it.startsWith("text:") }.drop(1).all { it.endsWith(":0") },
        )
    }

    @Test
    fun `分帧边界不切代理对`() {
        val remote = FakeRemote()
        val composer = composer()
        // U+10000 是增补平面字符，占 2 个 UTF-16 码元：1 + 300*2 = 601 码元，
        // 第一个 256 边界正好落在一对代理的中间（draft[255] 是高代理）。
        val astral = String(Character.toChars(0x10000))
        val draft = "a" + astral.repeat(300)
        composer.edit(draft)
        val result = composer.send { chunk -> remote.deliver(chunk) }
        assertTrue(result is KeyboardComposer.Result.Sent)
        assertEquals("代理对回退后仍是三帧", 3, remote.texts.size)
        for (frame in remote.texts.dropLast(1)) {
            assertFalse(
                "帧尾不得停在孤立高代理上",
                Character.isHighSurrogate(frame.last()),
            )
        }
        assertEquals("分帧不许丢字", draft, remote.texts.joinToString(""))
    }

    // ---------- ⌫/⏎ 本地编辑（457 一轮反馈：缓冲非空时绝不单独漏到远端） ----------

    @Test
    fun `退格按码点回退草稿不拆代理对`() {
        val composer = composer()
        val astral = String(Character.toChars(0x10000))
        composer.edit("a" + astral + "b")
        assertTrue(composer.editKey("backspace"))
        assertEquals("a" + astral, composer.draft)
        composer.editKey("backspace")
        assertEquals("退格一次回退一整个码点（代理对成对消失）", "a", composer.draft)
    }

    @Test
    fun `回车键把换行追加进草稿`() {
        val composer = composer()
        composer.edit("ab")
        assertTrue(composer.editKey("enter"))
        assertEquals("ab\n", composer.draft)
    }

    @Test
    fun `空草稿或其它键返回false走远端`() {
        val composer = composer()
        assertFalse("空草稿 = 裸键是合法远端键", composer.editKey("backspace"))
        assertFalse("空草稿 = 裸键是合法远端键", composer.editKey("enter"))
        composer.edit("abc")
        assertFalse("别的键（Home 等）不是本地编辑", composer.editKey("home"))
        assertEquals("其它键不许碰草稿", "abc", composer.draft)
    }
}
